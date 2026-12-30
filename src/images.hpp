// SPDX-License-Identifier: MIT
#pragma once
#include "codec.hpp"
#include "exif.hpp"
#include "library.hpp"
#include "eui/image.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace sprig {
using Texture = std::shared_ptr<const eui::GpuImage>;
Texture upload(const Bitmap& bitmap, Texture reuse = {});

struct Picture {
    std::string path;
    Bitmap bitmap;
    DecodeInfo info;
    Exif exif;
    Texture texture;
    std::uint64_t bytes = 0;
    std::string modified, created;
    bool loaded = false; // Final decode finished. A quick texture can be visible earlier.
};

struct SampleArea {
    int width, height; // Whole image in physical display pixels, before rotation.
    int x, y, w, h;    // Visible part, in the same coordinates.
};

class PhotoSampler {
public:
    PhotoSampler();
    ~PhotoSampler();
    Texture sample(const Texture& source, std::uint64_t revision, SampleArea area, bool moving);
    void clear();
private:
    struct Renderer;
    std::unique_ptr<Renderer> renderer;
};

// Only the UI thread owns GPU objects. Workers receive the latest visible set
// and never need to touch the library, widgets, or OpenGL context.
class Images {
public:
    explicit Images(const std::string& profile);
    ~Images();
    void show(std::string path, bool reload = false);
    void retryFailed();
    void poll();
    const Texture* thumbnail(const Photo&, int edge);
    void prefetch(const std::vector<Photo>& photos,int first,int end,int edge,int columns);
    PhotoSampler sampler;
    void finishFrame();
    bool busy();
    Picture current;
private:
    enum Priority { Visible, Nearby, Refine };
    struct Job { std::string path, key; int edge; std::uint64_t serial; Priority priority=Visible; };
    struct Result { Job job; Picture image; bool preview; };
    struct Entry { Texture texture; std::uint64_t used, bytes; bool preview; };
    void run(bool foreground);
    std::string dir;
    std::atomic<std::uint64_t> serial{0};
    std::uint64_t frame=0, memory=0;
    std::vector<Job> next[3]; // Visible gaps, adjacent rows, full-quality replacements.
    std::unordered_map<std::string,Entry> cache;
    std::mutex mutex;
    std::condition_variable signal;
    bool stop=false;
    std::unordered_set<std::string> active;
    std::deque<Job> pending;
    std::deque<Result> ready;
    std::vector<std::thread> workers;
};
} // namespace sprig
