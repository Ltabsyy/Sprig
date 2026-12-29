// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sprig {

struct Bitmap {
    int width = 0, height = 0;
    std::vector<unsigned char> rgba; // Top to bottom, straight alpha.

    explicit operator bool() const {
        return width > 0 && height > 0 &&
               rgba.size() == std::size_t(width) * height * 4;
    }
};

struct DecodeInfo {
    int width = 0, height = 0; // Original size after applying EXIF orientation.
    bool vectorImage = false;
    std::vector<Bitmap> extraFrames; // GIF frames 1..N-1. decode returns frame 0.
    std::vector<int> delays; // Milliseconds per frame, including frame 0.
};

using CancelCheck = std::function<bool()>;

// Keep one decoder on the stack of each image worker. Its native resources
// belong to the calling thread and must be released before that thread exits.
class Decoder {
public:
    Decoder();
    ~Decoder();
    // Pass an existing EXIF orientation (1..8) to avoid reopening the file.
    // Zero lets the decoder look it up, including for one-shot decodes.
    // Cancellation returns an empty bitmap and discards partial frame data.
    Bitmap decode(const std::string& path, int maxEdge = 0,
                  DecodeInfo* info = nullptr, bool forDisplay = false, int orientation = 0,
                  const CancelCheck& cancel = {});
    Bitmap thumbnail(const std::string& path, int edge, bool* preview = nullptr);
private:
    struct Backend;
    std::unique_ptr<Backend> backend;
    enum class Mode { Normal, Display, Thumbnail };
    Bitmap decodeImpl(const std::string& path, int maxEdge, DecodeInfo* info,
                      Mode mode, int orientation = 0, bool* preview = nullptr,
                      const CancelCheck& cancel = {});
};

// UTF-8 paths. maxEdge = 0 requests full resolution. Failure returns an empty bitmap.
// Display mode decodes animated GIFs and renders small SVGs at viewing resolution.
Bitmap decode(const std::string& path, int maxEdge = 0,
              DecodeInfo* info = nullptr, bool forDisplay = false);
// Crop before scaling so a panoramic source still supplies a full tile.
// Supplying preview allows a fast decoder-native first pass. When flagged,
// use it in memory only and call again without preview for the final tile.
Bitmap decodeThumbnail(const std::string& path, int edge, bool* preview = nullptr);
// Supersampled, square SVG for the application artwork and toolbar.
Bitmap renderIcon(std::string svg, int pixels);
Bitmap rotated(const Bitmap& image, int clockwiseQuarterTurns);

// Writes only pixels, never overwrites an existing path.
bool savePngCopy(const Bitmap& image, const std::string& path);

} // namespace sprig
