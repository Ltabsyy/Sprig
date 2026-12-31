// SPDX-License-Identifier: MIT
#include "video.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

namespace sprig {
std::string videoTime(double seconds){
    const int s=int(std::clamp(seconds,0.,2147483647.));
    char text[32];
    if(s>=3600) std::snprintf(text,sizeof text,"%d:%02d:%02d",s/3600,s/60%60,s%60);
    else std::snprintf(text,sizeof text,"%d:%02d",s/60,s%60);
    return text;
}
namespace {
constexpr int rate=VideoSink::sampleRate;
constexpr int maxPixels=4096*2304;
void check(int rc,const char* why="视频数据不完整，无法继续播放"){
    if(rc<0) throw std::runtime_error(why);
}
struct Input {
    AVFormatContext* file=avformat_alloc_context();
    AVCodecContext *video=nullptr,*audio=nullptr;
    AVFrame* frame=av_frame_alloc();
    AVFrame* previous=nullptr;
    AVPacket* packet=av_packet_alloc();
    SwrContext* resampler=nullptr;
    ~Input(){
        swr_free(&resampler);
        av_packet_free(&packet);
        av_frame_free(&frame);
        av_frame_free(&previous);
        avcodec_free_context(&video);
        avcodec_free_context(&audio);
        avformat_close_input(&file);
    }
    bool attach(AVCodecContext*& ctx,AVStream* s,int threads){
        auto decoder=avcodec_find_decoder(s->codecpar->codec_id);
        if(!decoder) return false;
        ctx=avcodec_alloc_context3(decoder);
        if(!ctx) throw std::bad_alloc();
        check(avcodec_parameters_to_context(ctx,s->codecpar));
        ctx->pkt_timebase=s->time_base;
        ctx->thread_count=threads;
        ctx->max_pixels=maxPixels;
        if(avcodec_open2(ctx,decoder,nullptr)>=0) return true;
        avcodec_free_context(&ctx);
        return false;
    }
};
struct Scale {
    SwsContext* ctx=nullptr;
    AVFrame* out=nullptr;
    ~Scale(){av_frame_free(&out);sws_free_context(&ctx);}
    AVFrame* convert(AVFrame* f,AVPixelFormat fmt,int w,int h,bool tone=false){
        if(!ctx){
            ctx=sws_alloc_context();
            out=av_frame_alloc();
            if(!ctx || !out) throw std::bad_alloc();
            ctx->threads=2;
            ctx->intent=SWS_INTENT_PERCEPTUAL;
        }
        av_frame_unref(out);
        out->width=w; out->height=h; out->format=fmt;
        out->color_primaries=tone?AVCOL_PRI_BT709:f->color_primaries;
        out->color_trc=tone?AVCOL_TRC_BT709:f->color_trc;
        out->colorspace=fmt==AV_PIX_FMT_RGBA?AVCOL_SPC_RGB:tone?AVCOL_SPC_BT709:f->colorspace;
        out->color_range=fmt==AV_PIX_FMT_RGBA?AVCOL_RANGE_JPEG:f->color_range;
        out->chroma_location=fmt==AV_PIX_FMT_RGBA?AVCHROMA_LOC_UNSPECIFIED:f->chroma_location;
        check(sws_scale_frame(ctx,out,f),"无法转换此视频的色彩格式");
        return out;
    }
};
bool isHdr(AVColorTransferCharacteristic trc){
    return trc==AVCOL_TRC_SMPTE2084 || trc==AVCOL_TRC_ARIB_STD_B67;
}
struct Converter {
    Scale reduce,convert;
    AVFrame* prepare(AVFrame* f,int limit){
        const bool hdr=isHdr(f->color_trc);
        if(hdr) limit=std::min(limit,960);
        const double scale=std::min(1.,double(limit)/std::max(f->width,f->height));
        const int w=std::max(2,int(f->width*scale+.5)&~1), h=std::max(2,int(f->height*scale+.5)&~1);
        if(f->colorspace==AVCOL_SPC_UNSPECIFIED)
            f->colorspace=f->height>=720?AVCOL_SPC_BT709:AVCOL_SPC_SMPTE170M;
        if(hdr){
            f=reduce.convert(f,AV_PIX_FMT_YUV420P10LE,w,h);
            return convert.convert(f,AV_PIX_FMT_YUV420P,w,h,true);
        }
        if(f->format==AV_PIX_FMT_YUV420P && f->width==w && f->height==h) return f;
        const auto desc=av_pix_fmt_desc_get(AVPixelFormat(f->format));
        const bool deep=desc && desc->comp[0].depth>8 && scale==1;
        return convert.convert(f,deep?AV_PIX_FMT_P010LE:AV_PIX_FMT_YUV420P,w,h);
    }
    eui::ImageFrame render(AVFrame* f,int edge){
        f=prepare(f,edge);
        const bool deep=f->format==AV_PIX_FMT_P010LE;
        eui::ImageFrame image;
        image.width=f->width; image.height=f->height;
        image.format=deep?eui::ImagePixelFormat::P010:eui::ImagePixelFormat::I420;
        using Space=eui::ImageColorSpace;
        image.colorSpace=f->colorspace==AVCOL_SPC_BT2020_NCL || f->colorspace==AVCOL_SPC_BT2020_CL?
            Space::BT2020:f->colorspace==AVCOL_SPC_BT709?Space::BT709:Space::BT601;
        image.colorRange=f->color_range==AVCOL_RANGE_JPEG?eui::ImageColorRange::Full:eui::ImageColorRange::Limited;
        auto plane=[&](int i,int stride){
            const int rows=i?f->height/2:f->height;
            auto data=std::make_shared<std::vector<std::uint8_t>>(rows*stride);
            for(int y=0;y<rows;++y)
                std::memcpy(data->data()+y*stride,f->data[i]+y*f->linesize[i],stride);
            return data;
        };
        image.stride=deep?2*f->width:f->width;
        image.stride1=deep?2*f->width:f->width/2;
        image.pixels=plane(0,image.stride);
        image.plane1=plane(1,image.stride1);
        if(!deep){image.stride2=image.stride1; image.plane2=plane(2,image.stride2);}
        return image;
    }
    Bitmap poster(AVFrame* f,int edge,const VideoInfo& info){
        // Crop in source coordinates before converting so panoramas stay bounded.
        const double ratio=info.aspect*f->height/f->width;
        const int w=std::clamp(int(f->height/ratio+.5),1,f->width);
        const int h=std::clamp(int(f->width*ratio+.5),1,f->height);
        f->crop_left=(f->width-w)/2;
        f->crop_right=f->width-w-f->crop_left;
        f->crop_top=(f->height-h)/2;
        f->crop_bottom=f->height-h-f->crop_top;
        check(av_frame_apply_cropping(f,AV_FRAME_CROP_UNALIGNED));
        if(isHdr(f->color_trc)) f=prepare(f,edge);
        Scale rgba;
        f=rgba.convert(f,AV_PIX_FMT_RGBA,edge,edge);
        Bitmap b{edge,edge,std::vector<unsigned char>(edge*edge*4)};
        for(int y=0;y<edge;++y)
            std::memcpy(b.rgba.data()+y*edge*4,f->data[0]+y*f->linesize[0],edge*4);
        return info.angle?rotated(b,-info.angle/90):std::move(b);
    }
};

void read(const std::string& path,double target,const std::atomic_bool& cancel,VideoSink& sink,
          int edge=0,Bitmap* poster=nullptr){
    Input r;
    if(!r.file || !r.frame || !r.packet) throw std::bad_alloc();
    if(cancel) return;
    r.file->interrupt_callback={[](void* p)->int{return static_cast<std::atomic_bool*>(p)->load();},
                                const_cast<std::atomic_bool*>(&cancel)};
    r.file->probesize=2*1024*1024;
    r.file->max_analyze_duration=AV_TIME_BASE;
    r.file->max_streams=64;
    r.file->max_index_size=4*1024*1024;
    check(avformat_open_input(&r.file,path.c_str(),nullptr,nullptr),"无法打开视频，请检查文件是否完整");
    check(avformat_find_stream_info(r.file,nullptr),"无法读取视频信息");
    const int vi=av_find_best_stream(r.file,AVMEDIA_TYPE_VIDEO,-1,-1,nullptr,0);
    check(vi,"文件中没有视频轨道");
    auto v=r.file->streams[vi];
    if(v->disposition&AV_DISPOSITION_ATTACHED_PIC) throw std::runtime_error("文件中只有封面图片");
    const auto p=v->codecpar;
    VideoInfo info;
    info.width=p->width; info.height=p->height;
    info.hdr=isHdr(p->color_trc);
    info.codec=avcodec_get_name(p->codec_id);
    auto sd=av_packet_side_data_get(p->coded_side_data,p->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
    if(sd && sd->size>=9*sizeof(int32_t)){
        auto a=av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
        if(std::isfinite(a)) info.angle=90*int(std::lround(a/90));
    }
    const double tb=av_q2d(v->time_base);
    const auto base=v->start_time==AV_NOPTS_VALUE?0:v->start_time;
    if(v->duration>0) info.duration=v->duration*tb;
    else if(r.file->duration>0) info.duration=double(r.file->duration)/AV_TIME_BASE;
    auto fps=av_guess_frame_rate(r.file,v,nullptr);
    if(fps.num>0 && fps.den>0) info.fps=av_q2d(fps);
    const auto ar=av_guess_sample_aspect_ratio(r.file,v,nullptr);
    const double sar=ar.num>0 && ar.den>0?std::clamp(av_q2d(ar),.05,20.):1.;
    if(p->height>0 && p->width>0) info.aspect=p->width*sar/p->height;
    const auto pixels=int64_t(p->width)*p->height;
    const int ai=av_find_best_stream(r.file,AVMEDIA_TYPE_AUDIO,-1,vi,nullptr,0);
    if(ai>=0){
        auto a=r.file->streams[ai];
        info.audio=avcodec_get_name(a->codecpar->codec_id);
        info.silent=!avcodec_find_decoder(a->codecpar->codec_id);
    }
    if(pixels>maxPixels || !r.attach(r.video,v,poster?1:pixels>1920*1080?3:2)){
        sink.open(info);
        if(pixels>maxPixels) throw std::runtime_error("视频分辨率超出 4K 播放范围");
        throw std::runtime_error("暂不支持此视频编码（"+info.codec+"）");
    }
    if(!poster && ai>=0 && !info.silent && sink.sound)
        info.silent=!r.attach(r.audio,r.file->streams[ai],1);
    if(!sink.open(info)) avcodec_free_context(&r.audio);
    if(cancel) return;
    // MPEG-TS may seek to a non-key packet. Decode a short lead-in so
    // the decoder gets the sequence header before the requested frame.
    const bool ts=std::strcmp(r.file->iformat->name,"mpegts")==0;
    const double seek=target-(ts?2.:target>=info.duration-.25?.25:0.);
    if(seek>0){
        check(av_seek_frame(r.file,vi,base+int64_t(seek/tb),AVSEEK_FLAG_BACKWARD),"视频无法跳转到此处");
        avcodec_flush_buffers(r.video);
        if(r.audio) avcodec_flush_buffers(r.audio);
    }
    Converter converter;
    std::vector<float> samples;
    double nextSound=0,nextFrame=target,previousTime=0;
    const double step=info.fps>0?1/info.fps:.04;
    bool shown=false;
    auto sendSound=[&](const uint8_t** data,int count){
        int capacity=swr_get_out_samples(r.resampler,count);
        if(capacity<0 || capacity>rate*4) throw std::runtime_error("音频帧过大");
        samples.resize(std::max(256,capacity)*2);
        auto dst=reinterpret_cast<uint8_t*>(samples.data());
        const int n=swr_convert(r.resampler,&dst,int(samples.size()/2),data,count);
        check(n,"音频转换失败");
        const int skip=int(std::clamp((target-nextSound)*rate+.5,0.,double(n)));
        if(n>skip) sink.sound(samples.data()+skip*2,n-skip,nextSound+double(skip)/rate);
        nextSound+=double(n)/rate;
        return n;
    };
    auto display=[&](AVFrame* f,double pos){
        if(poster) *poster=converter.poster(f,edge,info);
        else sink.frame(converter.render(f,sink.displayEdge?sink.displayEdge->load():1920),
                        std::max(0.,pos));
        shown=true;
    };
    auto feed=[&](AVCodecContext* ctx,AVPacket* packet){
        int rc=avcodec_send_packet(ctx,packet);
        if(rc==AVERROR_INVALIDDATA) return;
        check(rc);
        while(!cancel){
            AVFrame* f=r.frame;
            rc=avcodec_receive_frame(ctx,f);
            if(rc==AVERROR(EAGAIN) || rc==AVERROR_EOF || rc==AVERROR_INVALIDDATA) break;
            check(rc);
            const auto stamp=f->best_effort_timestamp;
            if(ctx==r.video){
                const double pos=stamp==AV_NOPTS_VALUE?nextFrame:(double(stamp)-base)*tb;
                nextFrame=pos+(f->duration>0?f->duration*tb:step);
                if(nextFrame<=target+.00001){
                    // Container duration can include audio padding beyond the
                    // final picture. Retain one decoded frame until seek lands.
                    if(target>0 && !shown){
                        if(!r.previous) r.previous=av_frame_alloc();
                        if(!r.previous) throw std::bad_alloc();
                        av_frame_unref(r.previous);
                        av_frame_move_ref(r.previous,f);
                        previousTime=pos;
                    }
                    continue;
                }
                if(r.previous) av_frame_free(&r.previous);
                display(f,pos);
                if(poster) return;
            }else{
                if(!r.resampler){
                    AVChannelLayout stereo=AV_CHANNEL_LAYOUT_STEREO;
                    check(swr_alloc_set_opts2(&r.resampler,&stereo,AV_SAMPLE_FMT_FLT,rate,
                        &f->ch_layout,AVSampleFormat(f->format),f->sample_rate,0,nullptr));
                    check(swr_init(r.resampler));
                }
                if(stamp!=AV_NOPTS_VALUE){
                    const double pts=stamp*av_q2d(r.file->streams[ai]->time_base)-base*tb;
                    if(std::abs(nextSound-pts)>.01) nextSound=pts;
                }
                sendSound(const_cast<const uint8_t**>(f->extended_data),f->nb_samples);
            }
        }
    };
    while(!cancel && !(poster && shown)){
        int rc=av_read_frame(r.file,r.packet);
        if(cancel) return;
        if(rc==AVERROR_EOF){
            feed(r.video,nullptr);
            if(r.audio) feed(r.audio,nullptr);
            if(r.resampler) while(!cancel && sendSound(nullptr,0)){}
            break;
        }
        check(rc);
        if(r.packet->stream_index==vi) feed(r.video,r.packet);
        else if(r.audio && r.packet->stream_index==ai) feed(r.audio,r.packet);
        av_packet_unref(r.packet);
    }
    if(!shown && !cancel && r.previous) display(r.previous,previousTime);
    if(!shown && !cancel) throw std::runtime_error("无法读取视频画面");
}
} // namespace
Bitmap videoPoster(const std::string& path,int edge,int& seconds,const std::atomic_bool& cancel){
    VideoSink sink;
    sink.open=[&](const VideoInfo& info){
        seconds=int(std::clamp(std::round(info.duration),0.,2147483647.));
        return false;
    };
    Bitmap result;
    read(path,0,cancel,sink,edge,&result);
    return result;
}
void decodeVideo(const std::string& path,double seek,const std::atomic_bool& cancel,VideoSink sink){
    read(path,seek,cancel,sink);
}
} // namespace sprig
