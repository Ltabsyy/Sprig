// SPDX-License-Identifier: MIT
#pragma once
#include "codec.hpp"
#include "video.hpp"
#include "formats.hpp"
#include "exif.hpp"
#include "library.hpp"
#include "eui/image.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace sprig {
using Texture = std::shared_ptr<const eui::GpuImage>;
Texture upload(const Bitmap& bitmap, Texture reuse = {});
Bitmap readTexture(const Texture& texture);

struct Picture {
    std::string path;
    Bitmap bitmap; // After upload only animations need the first frame on the CPU.
    DecodeInfo info;
    Exif exif;
    Texture texture;
    std::uint64_t bytes = 0;
    std::string modified, created;
    bool loaded = false;
    bool reduced() const {
        return texture && !info.vectorImage &&
            (texture->descriptor().width!=info.width || texture->descriptor().height!=info.height);
    }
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
    explicit Images(const std::string& profile,bool silentDevice=false);
    ~Images();
    void show(std::string path, bool reload = false);
    void retryFailed();
    void poll();
    const Texture* thumbnail(const Photo&, int edge,int* seconds=nullptr);
    void prefetch(const std::vector<Photo>& photos,int first,int end,int edge,int columns);
    VideoPlayer video;
    PhotoSampler sampler;
    void finishFrame();
    bool busy();
    Picture current;
private:
    enum Priority { Visible, Nearby, Refine };
    struct Job { std::string path; std::uint64_t key; int edge; Priority priority=Visible; };
    struct Result { std::uint64_t key; bool preview; Bitmap bitmap; int seconds; };
    struct Entry { Texture texture; std::uint64_t used, bytes; bool preview; int seconds; };
    void run(bool foreground,bool posters);
    bool silentDevice,startedPosters=false;
    std::filesystem::path dir;
    std::uint64_t frame=0, memory=0;
    std::vector<Job> next[3]; // Visible gaps, adjacent rows, full-quality replacements.
    std::unordered_map<std::uint64_t,Entry> cache;
    std::mutex mutex;
    std::condition_variable signal;
    bool stop=false, loading=false;
    // One full-size decode at a time. A new request replaces any pending result.
    std::atomic_bool cancel{false};
    std::string requested;
    std::optional<Picture> decoded;
    std::unordered_set<std::uint64_t> activeTiles;
    std::deque<Job> pending,posters;
    std::atomic_bool cancelPoster{false};
    std::uint64_t posterKey=0;
    std::deque<Result> ready;
    std::vector<std::thread> workers;
};
} // namespace sprig
