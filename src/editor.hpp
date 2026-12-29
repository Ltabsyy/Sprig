// SPDX-License-Identifier: MIT
#pragma once

#include "codec.hpp"
#include <cstdint>
#include <deque>

namespace sprig {

class Editor {
public:
    void reset(Bitmap image = {});
    const Bitmap& image() const { return current_; }
    bool dirty() const { return trimmed_ || canUndo(); }
    bool canUndo() const { return !past_.empty(); }
    bool canRedo() const { return !future_.empty(); }
    bool undo() { return restore(past_, future_); }
    bool redo() { return restore(future_, past_); }
    bool rotate(int clockwiseQuarterTurns);
    bool crop(int x, int y, int width, int height);

    // Coordinates and brush diameter in image pixels. rgb is 0xRRGGBB.
    // Each stroke is one undoable operation, including a single dot.
    bool beginStroke(float x, float y, float diameter, std::uint32_t rgb, bool mosaic);
    bool strokeTo(float x, float y);
    void endStroke() { drawing_ = false; }

private:
    bool restore(std::deque<Bitmap>& from, std::deque<Bitmap>& to);
    bool commit(Bitmap next);
    void paint(float x, float y);
    Bitmap current_;
    std::deque<Bitmap> past_, future_;
    bool trimmed_ = false, drawing_ = false, mosaic_ = false;
    float x_ = 0, y_ = 0, diameter_ = 1;
    std::uint32_t rgb_ = 0;
};

} // namespace sprig
