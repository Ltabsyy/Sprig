// SPDX-License-Identifier: MIT
#include "video.hpp"
#include <miniaudio.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace sprig {
namespace {
using Clock=std::chrono::steady_clock;
constexpr int rate=VideoSink::sampleRate;
struct Frame { eui::ImageFrame image; double time; };
// Each seek gets a separate timeline. The old device callback can only see
// its own cancelled timeline and therefore cannot consume the new audio.
struct Session {
    std::string path;
    double offset=0;
    bool silentDevice=false;
    std::atomic_bool cancel{false},running{false};
    std::atomic<float> gain{1};
    std::atomic_int displayEdge{1920};
    std::atomic<int64_t> played{0};
    std::mutex mutex;
    std::condition_variable space;
    std::deque<Frame> pending;
    VideoInfo info;
    std::string error;
    bool audio=false,done=false;
    double end=0;
    Clock::time_point last;
    uint64_t sequence=0;

    void stop(){
        {std::lock_guard guard(mutex);cancel=true;}
        space.notify_all();
    }
};

// Single producer and single consumer. The device callback never takes a
// lock, allocates memory or calls the decoder. Gaps in the track play silence.
struct Audio {
    struct Sample {int64_t index; float left,right;};
    Session& session;
    ma_context context{};
    ma_device device{};
    bool initialized=false,opened=false;
    std::vector<Sample> ring;
    std::atomic<unsigned> head{0},tail{0};
    explicit Audio(Session& s):session(s){}
    ~Audio(){
        if(opened) ma_device_uninit(&device);
        if(initialized) ma_context_uninit(&context);
    }
    static void callback(ma_device* d,void* out,const void*,ma_uint32 count){
        auto& a=*static_cast<Audio*>(d->pUserData);
        auto& s=a.session;
        auto data=static_cast<float*>(out);
        std::fill_n(data,count*2,0.f);
        if(!s.running || s.cancel) return;
        const auto start=s.played.load();
        const float gain=s.gain;
        auto i=a.head.load();
        const auto end=a.tail.load();
        while(i!=end){
            const auto& sample=a.ring[i];
            const auto pos=sample.index-start;
            if(pos>=count) break;
            if(pos>=0){
                data[pos*2]=sample.left*gain;
                data[pos*2+1]=sample.right*gain;
            }
            i=(i+1)%rate;
        }
        a.head=i;
        s.played+=count;
    }
    bool init(){
        const ma_backend backend=ma_backend_null;
        initialized=ma_context_init(session.silentDevice?&backend:nullptr,session.silentDevice?1:0,
                                    nullptr,&context)==MA_SUCCESS;
        if(!initialized || (session.silentDevice && context.backend!=backend)) return false;
        ring.resize(rate);
        auto config=ma_device_config_init(ma_device_type_playback);
        config.playback.format=ma_format_f32;
        config.playback.channels=2;
        config.sampleRate=rate;
        config.periodSizeInFrames=480;
        config.dataCallback=callback;
        config.pUserData=this;
        opened=ma_device_init(&context,&config,&device)==MA_SUCCESS;
        return opened && ma_device_start(&device)==MA_SUCCESS;
    }
    void write(const float* data,int n,double pts){
        int64_t index=std::llround((pts-session.offset)*rate);
        while(n>0 && !session.cancel){
            auto i=tail.load();
            const auto available=(head.load()+rate-i-1)%rate;
            if(!available){
                // Some containers put more than a second of audio before the
                // first video packet. Leave room for the decoder to reach it.
                if(!session.running){
                    std::lock_guard guard(session.mutex);
                    if(!session.sequence && session.pending.empty()) return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
            }
            const int count=std::min(n,int(available));
            for(int k=0;k<count;++k){
                ring[i]={index++,data[0],data[1]};
                data+=2;
                i=(i+1)%rate;
            }
            tail=i;
            n-=count;
        }
    }
};

void play(Session& s){
    Audio audio(s);
    VideoSink sink;
    sink.displayEdge=&s.displayEdge;
    sink.open=[&](const VideoInfo& info){
        const bool sound=!info.audio.empty() && !info.silent && !s.cancel && audio.init();
        std::lock_guard guard(s.mutex);
        s.info=info;
        s.audio=sound;
        s.info.silent=!info.audio.empty() && !sound;
        return sound;
    };
    sink.sound=[&](const float* data,int n,double pts){audio.write(data,n,pts);};
    sink.frame=[&](eui::ImageFrame frame,double time){
        std::unique_lock guard(s.mutex);
        s.space.wait(guard,[&]{return s.cancel || s.pending.size()<3;});
        if(s.cancel) return;
        s.pending.push_back({std::move(frame),time});
        s.end=time+(s.info.fps>0?1/s.info.fps:.04);
    };
    try {
        decodeVideo(s.path,s.offset,s.cancel,std::move(sink));
    } catch(const std::exception& e){
        std::lock_guard guard(s.mutex);
        s.error=e.what();
    }
    // Keep the device alive until the last queued frame has been displayed.
    std::unique_lock guard(s.mutex);
    s.done=true;
    s.space.wait(guard,[&]{return s.cancel.load();});
}
} // namespace

struct VideoPlayer::Worker {
    std::mutex mutex;
    std::condition_variable signal;
    bool stop=false;
    std::shared_ptr<Session> next,current;
    std::thread thread;
    Worker():thread([this]{
        for(;;){
            std::unique_lock guard(mutex);
            signal.wait(guard,[&]{return stop || next;});
            if(stop) return;
            auto session=std::move(next);
            guard.unlock();
            if(!session->cancel) play(*session);
        }
    }){}
    ~Worker(){
        replace({});
        {std::lock_guard guard(mutex);stop=true;}
        signal.notify_one();
        thread.join();
    }
    void replace(std::shared_ptr<Session> session){
        if(current) current->stop();
        current=std::move(session);
        {std::lock_guard guard(mutex);next=current;}
        signal.notify_one();
    }
};
VideoPlayer::VideoPlayer()=default;
VideoPlayer::~VideoPlayer()=default;

void VideoPlayer::close(){
    if(worker) worker->replace({});
    stream.reset();
    path.clear();
    info={};
    error.clear();
    ready=ended=paused=false;
    position=0;
}
void VideoPlayer::open(const std::string& file,bool silentDevice){
    close();
    path=file;
    silent=silentDevice;
    if(active()) start(0);
}
void VideoPlayer::start(double seconds){
    if(!worker) worker=std::make_unique<Worker>();
    auto next=std::make_shared<Session>();
    next->offset=position=seconds;
    next->path=path;
    next->silentDevice=silent;
    next->gain=gain;
    ready=ended=false;
    error.clear();
    worker->replace(std::move(next));
}
void VideoPlayer::displaySize(float edge){
    if(worker && worker->current)
        worker->current->displayEdge=edge>2560?4096:edge>1920?2560:1920;
}
void VideoPlayer::volume(float value){
    gain=std::clamp(value,0.f,1.f);
    if(worker && worker->current) worker->current->gain=gain;
}
void VideoPlayer::seek(double seconds){
    if(!active() || info.duration<=0) return;
    const double last=std::max(0.,info.duration-(info.fps>0?1/info.fps:.05));
    start(std::clamp(seconds,0.,last));
}
void VideoPlayer::toggle(){
    if(!active()) return;
    if(ended || !error.empty()){paused=false; start(0);return;}
    paused=!paused;
    auto& s=*worker->current;
    s.running=ready && !paused;
    s.last=Clock::now();
}
void VideoPlayer::poll(){
    if(!worker || !worker->current) return;
    auto session=worker->current;
    auto& s=*session;
    std::unique_lock guard(s.mutex);
    if(!s.info.codec.empty()) info=s.info;
    if(!s.error.empty()){
        error=s.error;
        stream.reset();
        guard.unlock();
        worker->replace({});
        return;
    }
    const auto now=Clock::now();
    if(s.running){
        if(s.audio) position=s.offset+double(s.played)/rate;
        else position+=std::chrono::duration<double>(now-s.last).count();
    }
    s.last=now;
    if(!s.pending.empty() && (!ready || s.pending.front().time<=position+.004)){
        while(s.pending.size()>1 && s.pending[1].time<=position) s.pending.pop_front();
        auto frame=std::move(s.pending.front());
        s.pending.pop_front();
        s.space.notify_one();
        if(!ready) stream=std::make_shared<eui::ImageStream>(1);
        frame.image.sequence=++s.sequence;
        if(!stream->submit(std::move(frame.image))){
            s.error="显卡无法显示此视频帧";
            return;
        }
        ready=true;
        s.running=!paused;
    }
    if(s.done && s.pending.empty() && ready){
        const double end=info.duration>0 && std::abs(info.duration-s.end)<1?info.duration:s.end;
        if(position>=end){
            position=info.duration=end;
            ended=paused=true;
            guard.unlock();
            worker->replace({});
        }
    }
}
} // namespace sprig
