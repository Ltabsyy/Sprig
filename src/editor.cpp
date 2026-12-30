// SPDX-License-Identifier: MIT
#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <utility>

namespace sprig {
namespace {
constexpr std::size_t historyLimit = 192u * 1024 * 1024;

unsigned char* pixel(Bitmap& image, int x, int y) {
    return image.rgba.data() + (std::size_t(y)*image.width+x)*4;
}

// Sample the image as it was at the start of this stroke. Using a stable
// grid prevents overlaps from averaging the same area over and over.
void tile(Bitmap& out, const Bitmap& before, int x, int y, int w, int h) {
    unsigned sums[4] = {}, count = 0;
    const int dx = std::max(1, w / 12), dy = std::max(1, h / 12);
    for (int j = y; j < y+h; j += dy) {
        for (int i = x; i < x+w; i += dx) {
            const auto* p = before.rgba.data() + (std::size_t(j)*before.width+i)*4;
            for (int c = 0; c < 3; ++c) sums[c] += p[c] * p[3];
            sums[3] += p[3];
            ++count;
        }
    }
    unsigned char color[4]{};
    if (sums[3]) {
        for (int c = 0; c < 3; ++c) color[c] = static_cast<unsigned char>(sums[c]/sums[3]);
        color[3] = static_cast<unsigned char>(sums[3]/count);
    }
    for (int j = y; j < y+h; ++j) {
        auto* dst = pixel(out,x,j);
        for (int i = 0; i < w; ++i) std::memcpy(dst + i*4, color, 4);
    }
}

void blend(unsigned char* dst, std::uint32_t rgb, float coverage) {
    const float src = std::min(1.f, coverage);
    const float bg = (1.f-src) * (dst[3]/255.f);
    const float alpha = src + bg;
    for (int c = 0; c < 3; ++c) {
        const auto channel = (rgb >> (16 - 8*c)) & 255;
        dst[c] = static_cast<unsigned char>(std::round((src*channel + bg*dst[c]) / alpha));
    }
    dst[3] = static_cast<unsigned char>(std::round(255.f * alpha));
}
} // namespace

void Editor::reset(Bitmap image) {
    past_.clear();
    future_.clear();
    trimmed_ = drawing_ = false;
    current_ = std::move(image);
}

bool Editor::commit(Bitmap next) {
    if (!next) return false;
    try {
        past_.push_back(std::move(current_));
    } catch (const std::bad_alloc&) { return false; }
    current_ = std::move(next);
    future_.clear();
    endStroke();
    std::size_t bytes = 0;
    for (const auto& frame : past_) bytes += frame.rgba.size();
    while (past_.size() > 1 && (past_.size() > 32 || bytes > historyLimit)) {
        bytes -= past_.front().rgba.size();
        past_.pop_front();
        trimmed_ = true;
    }
    return true;
}

bool Editor::undo() {
    if (!canUndo()) return false;
    endStroke();
    try {
        future_.push_back(std::move(current_));
    } catch (const std::bad_alloc&) { return false; }
    current_ = std::move(past_.back());
    past_.pop_back();
    return true;
}

bool Editor::redo() {
    if (!canRedo()) return false;
    endStroke();
    try {
        past_.push_back(std::move(current_));
    } catch (const std::bad_alloc&) { return false; }
    current_ = std::move(future_.back());
    future_.pop_back();
    return true;
}

bool Editor::rotate(int turns) {
    return current_ && turns % 4 && commit(rotated(current_, turns));
}

bool Editor::crop(int x, int y, int w, int h) {
    if (!current_ || w <= 0 || h <= 0 || x < 0 || y < 0 ||
        x > current_.width-w || y > current_.height-h) return false;
    if (w == current_.width && h == current_.height) return true;
    Bitmap next{w,h,{}};
    try {
        next.rgba.resize(std::size_t(w)*h*4);
    } catch (const std::bad_alloc&) { return false; }
    for (int row = 0; row < h; ++row)
        std::memcpy(pixel(next,0,row), pixel(current_,x,row+y), std::size_t(w)*4);
    return commit(std::move(next));
}

bool Editor::beginStroke(float x, float y, float diameter, std::uint32_t rgb, bool mosaic) {
    if (!current_ || !std::isfinite(diameter) || diameter <= 0 ||
        !(x >= 0 && x <= current_.width && y >= 0 && y <= current_.height)) return false;
    try {
        if (!commit(current_)) return false;
    } catch (const std::bad_alloc&) { return false; }
    drawing_ = true;
    mosaic_ = mosaic;
    rgb_ = rgb;
    diameter_ = std::clamp(diameter, 1.f, 2.f * std::hypot(float(current_.width), float(current_.height)));
    x_ = std::clamp(x, .5f, current_.width-.5f);
    y_ = std::clamp(y, .5f, current_.height-.5f);
    paint(x_, y_);
    return true;
}

bool Editor::strokeTo(float x, float y) {
    if (!drawing_ || !std::isfinite(x) || !std::isfinite(y)) return false;
    x = std::clamp(x, .5f, current_.width-.5f);
    y = std::clamp(y, .5f, current_.height-.5f);
    if (x == x_ && y == y_) return false;
    paint(x,y);
    x_ = x;
    y_ = y;
    return true;
}

void Editor::paint(float x, float y) {
    const int step = mosaic_ ? std::max(3, int(std::round(diameter_/3))) : 1;
    const float radius = mosaic_ ? std::max(float(step), diameter_/2) : (diameter_+1)/2;
    const int x0 = std::max(0, int(std::min(x,x_)-radius)/step*step);
    const int y0 = std::max(0, int(std::min(y,y_)-radius)/step*step);
    const int x1 = std::min(current_.width, int(std::max(x,x_)+radius)+1);
    const int y1 = std::min(current_.height, int(std::max(y,y_)+radius)+1);
    const float dx = x - x_, dy = y - y_, len2 = dx*dx + dy*dy;

    // Distance to the whole segment, so sparsely delivered mouse events still
    // yield a continuous round-ended stroke, including on the image boundary.
    for (int j = y0; j < y1; j += step) {
        for (int i = x0; i < x1; i += step) {
            const int w = std::min(step, current_.width-i), h = std::min(step, current_.height-j);
            float u = i + .5f*w - x_, v = j + .5f*h - y_;
            float t = len2 > 0 ? std::clamp((u*dx + v*dy)/len2, 0.f, 1.f) : 0;
            u -= t * dx;
            v -= t * dy;
            const float distance2 = u*u + v*v;
            if (distance2 >= radius*radius) continue;
            if (mosaic_) tile(current_, past_.back(), i,j,w,h);
            else {
                const float amount = radius - std::sqrt(distance2);
                if (amount > 0) blend(pixel(current_,i,j), rgb_, amount);
            }
        }
    }
}
} // namespace sprig
