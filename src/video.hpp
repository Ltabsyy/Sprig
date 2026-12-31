// SPDX-License-Identifier: MIT
#pragma once
#include "codec.hpp"
#include "eui/image.h"
#include <atomic>

namespace sprig {
struct VideoInfo {
    int width=0, height=0, angle=0;
    double duration=0, fps=0, aspect=1;
    std::string codec, audio;
    bool hdr=false, silent=false;
};
std::string videoTime(double seconds);
Bitmap videoPoster(const std::string& path,int edge,int& seconds,const std::atomic_bool& cancel);

// Only the decoder thread touches the file, FFmpeg contexts and resampler.
// All timestamps refer to the video start, including the interleaved stereo PCM.
struct VideoSink {
    static constexpr int sampleRate=48000;
    const std::atomic_int* displayEdge=nullptr;
    std::function<bool(const VideoInfo&)> open;
    std::function<void(eui::ImageFrame,double)> frame;
    std::function<void(const float*,int,double)> sound;
};
void decodeVideo(const std::string& path,double seek,const std::atomic_bool& cancel,VideoSink sink);

class VideoPlayer {
public:
    VideoPlayer();
    ~VideoPlayer();
    void open(const std::string& path,bool silentDevice);
    void close();
    void poll();
    void toggle();
    void seek(double seconds);
    void volume(float value);
    void displaySize(float edge);
    bool active() const {return !path.empty();}
    bool waiting() const {return active() && !ready && error.empty();}
    bool playing() const {return active() && !paused && error.empty();}
    VideoInfo info;
    std::shared_ptr<eui::ImageStream> stream;
    double position=0;
    bool ready=false, paused=false, ended=false;
    std::string error;
private:
    struct Worker;
    std::unique_ptr<Worker> worker;
    std::string path;
    float gain=1;
    bool silent=false;
    void start(double seconds);
};
} // namespace sprig
