// SPDX-License-Identifier: MIT
#include "codec.hpp"
#include "formats.hpp"
#include "resample.hpp"
#include "exif.hpp"

#include "3rd/nanosvgrast.h"
#include "3rd/stb_image.h"
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <share.h>
#else
#include <unistd.h>
#endif

#if defined(_WIN32) && !defined(SPRIG_TEST_PORTABLE_CODEC)
#define SPRIG_WIC
#include <windows.h>
#include <wincodec.h>
#endif

namespace sprig {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
constexpr std::size_t MiB = 1024 * 1024;
constexpr std::size_t maxPixels = 192 * MiB / 4;
constexpr std::size_t maxFileSize = 256 * MiB;

bool fits(int width, int height, std::size_t limit = maxPixels) {
    return width > 0 && height > 0 && width <= 262144 && height <= 262144 &&
           std::uint64_t(width) * height <= limit;
}

Bitmap blank(int w, int h) {
    return {w, h, Bytes(std::size_t(w) * h * 4)};
}

void fitEdge(int& width, int& height, int edge) {
    const int longest = std::max(width, height);
    if (edge <= 0) return; // Full-resolution requests must never silently downscale.
    if (edge < longest) {
        const double factor = double(edge) / longest;
        width = std::max(1, int(std::round(width * factor)));
        height = std::max(1, int(std::round(height * factor)));
    }
    // A square high-resolution photo may exceed the memory cap even after
    // fitting the GPU's longest edge. Permit a smaller read-only preview.
    if (!fits(width, height)) {
        const double factor = std::sqrt(double(maxPixels) / width / height);
        width = std::max(1, int(width * factor));
        height = std::max(1, int(height * factor));
    }
}

Bitmap orient(const Bitmap& src, int tag, const CancelCheck& cancel = {}) {
    if (!src || (cancel && cancel())) return {};
    const bool transpose = tag >= 5 && tag <= 8;
    const bool reverseX = tag == 2 || tag == 3 || tag == 6 || tag == 7;
    const bool reverseY = tag == 3 || tag == 4 || tag == 7 || tag == 8;
    Bitmap result = transpose ? blank(src.height, src.width) : blank(src.width, src.height);
    for (int y = 0; y < src.height; ++y) {
        if (cancel && cancel()) return {};
        for (int x = 0; x < src.width; ++x) {
            int u = transpose ? y : x;
            int v = transpose ? x : y;
            if (reverseX) u = result.width - 1 - u;
            if (reverseY) v = result.height - 1 - v;
            std::memcpy(&result.rgba[(std::size_t(v) * result.width + u) * 4],
                        &src.rgba[(std::size_t(y) * src.width + x) * 4], 4);
        }
    }
    return result;
}

Bytes readFile(const fs::path& path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > std::streamoff(limit)) return {};
    Bytes bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

Bitmap resize(const unsigned char* source, int w, int h, int edge, bool square, const CancelCheck& cancel) {
    const int stride = w;
    if (square) {
        const int side = std::min(w, h);
        source += (std::size_t((h-side)/2) * stride + (w-side)/2) * 4;
        w = h = side;
    }
    int ow = w, oh = h;
    fitEdge(ow, oh, edge);
    return resample(w, h, ow, oh, [&](int y) {
        return cancel && cancel() ? nullptr : source + std::size_t(y)*stride*4;
    });
}

Bitmap rasterize(char* data, int edge, DecodeInfo& info, bool square, bool display=false) {
    std::unique_ptr<NSVGimage, decltype(&nsvgDelete)> image(
        nsvgParse(data, "px", 96.f), nsvgDelete);
    if (!image || !image->shapes ||
        !(image->width > 0 && image->width <= 262144) ||
        !(image->height > 0 && image->height <= 262144)) return {};
    info.width = int(std::ceil(image->width));
    info.height = int(std::ceil(image->height));
    info.vectorImage = true;
    int w = info.width, h = info.height;
    if (square) w = h = edge;
    else if (display && std::max(w,h) < std::min(edge,2048)) {
        const float scale = std::min(edge,2048) / std::max(image->width,image->height);
        if (!std::isfinite(scale)) return {};
        w = std::max(1,int(std::round(image->width*scale)));
        h = std::max(1,int(std::round(image->height*scale)));
    }
    else fitEdge(w, h, edge);
    if (!fits(w, h)) return {};
    std::unique_ptr<NSVGrasterizer, decltype(&nsvgDeleteRasterizer)> raster(
        nsvgCreateRasterizer(), nsvgDeleteRasterizer);
    if (!raster) return {};
    auto result = blank(w, h);
    const float scale = square ? edge / std::min(image->width, image->height)
                               : std::min(w / image->width, h / image->height);
    if (!std::isfinite(scale) || scale * std::max(image->width,image->height) > 10000000) return {};
    const float tx = square ? (w - image->width * scale) / 2 : 0;
    const float ty = square ? (h - image->height * scale) / 2 : 0;
    nsvgRasterize(raster.get(), image.get(), tx, ty, scale,
                  result.rgba.data(), w, h, w * 4);
    return result;
}

using Pixels = std::unique_ptr<unsigned char, decltype(&stbi_image_free)>;

// Decode one GIF subrectangle at a time. This avoids allocating an unbounded
// stack of full-size frames and keeps disposal-to-previous independent of stb.
Bitmap readGif(const fs::path& path, int edge, DecodeInfo& info, bool animate, bool square,
               const CancelCheck& cancel) {
    const auto bytes = readFile(path, 64 * MiB);
    if (bytes.size() < 13 || std::memcmp(bytes.data(), "GIF", 3) || (cancel && cancel())) return {};
    const auto word = [&](std::size_t at) { return bytes[at] + bytes[at+1]*256; };
    const auto palette = [](unsigned flags) -> unsigned {
        return (flags & 0x80) ? 6u << (flags & 7) : 0u;
    };
    const int w = word(6), h = word(8);
    if (!fits(w, h, 96 * MiB / 4)) return {};
    info.width = w;
    info.height = h;
    const std::size_t header = 13 + palette(bytes[10]);
    if (header >= bytes.size()) return {};
    std::size_t pos = header;
    auto skipBlocks = [&] {
        while (pos < bytes.size()) {
            const int length = bytes[pos++];
            if (!length) return true;
            pos += length;
        }
        return false;
    };
    auto canvas = blank(w, h);
    Bitmap first;
    Bytes control;
    int delay = 100, disposal = 0;
    stbi_set_flip_vertically_on_load_thread(0);
    while (pos < bytes.size()) {
        if (cancel && cancel()) return {};
        unsigned code = bytes[pos++];
        if (code == 0x3b) break;
        if (code == 0x21 && pos < bytes.size()) {
            unsigned label = bytes[pos++];
            if (label == 0xf9) {
                if (pos + 6 > bytes.size() || bytes[pos] != 4 || bytes[pos+5]) break;
                control.assign(bytes.begin()+pos-2, bytes.begin()+pos+6);
                disposal = (bytes[pos+1] >> 2) & 7;
                delay = word(pos+2) * 10;
                if (delay < 20) delay = 100;
            }
            if (!skipBlocks()) break;
            continue;
        }
        if (code != 0x2c || pos+9 > bytes.size()) break;
        const auto next = info.delays.size() + 1;
        if (next > 2048 || first.rgba.size() * next > 128 * MiB ||
            canvas.rgba.size() * next > 512 * MiB) {
            info.extraFrames.clear();
            info.delays.clear();
            break;
        }
        const auto frame = pos - 1;
        const int x = word(pos), y = word(pos+2), fw = word(pos+4), fh = word(pos+6);
        if (!fw || !fh || x+fw > w || y+fh > h) break;
        pos += 9 + palette(bytes[pos+8]);
        if (pos >= bytes.size() || bytes[pos++] > 8 || !skipBlocks()) break;
        Bytes one(bytes.begin(), bytes.begin()+header);
        std::memcpy(one.data()+6, bytes.data()+frame+5, 4);
        one.insert(one.end(), control.begin(), control.end());
        const auto descriptor = one.size();
        one.insert(one.end(), bytes.begin()+frame, bytes.begin()+pos);
        std::memset(one.data()+descriptor+1, 0, 4);
        one.push_back(0x3b);
        int iw = 0, ih = 0;
        Pixels pix(stbi_load_from_memory(one.data(), int(one.size()), &iw, &ih, nullptr, 4),
                   stbi_image_free);
        if (!pix || iw != fw || ih != fh) break;
        Bytes previous;
        if (animate && disposal == 3) previous = canvas.rgba;
        for (int j = 0; j < fh; ++j) {
            if (cancel && cancel()) return {};
            auto* dst = canvas.rgba.data() + ((j+y)*w+x)*4;
            const auto* src = pix.get() + j*fw*4;
            for (int i = 0; i < fw; ++i, dst += 4, src += 4) {
                if (src[3]) std::memcpy(dst, src, 4);
            }
        }
        auto scaled = resize(canvas.rgba.data(), w, h, edge, square, cancel);
        if (!scaled) return {};
        if (!first) first = std::move(scaled);
        else info.extraFrames.push_back(std::move(scaled));
        if (!animate) break;
        info.delays.push_back(delay);
        if (disposal == 3) canvas.rgba.swap(previous);
        if (disposal == 2) {
            for (int j = 0; j < fh; ++j)
                std::memset(canvas.rgba.data() + ((j+y)*w+x)*4, 0, fw*4);
        }
        delay = 100;
        disposal = 0;
        control.clear();
    }
    if (info.extraFrames.empty()) info.delays.clear();
    return first;
}

#ifdef SPRIG_WIC
template<class T> struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

#endif
} // namespace

struct Decoder::Backend {
#ifdef SPRIG_WIC
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> wic;
    Backend() {
        if (SUCCEEDED(init) || init == RPC_E_CHANGED_MODE)
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(&wic.p));
    }
    ~Backend() {
        if (wic.p) {
            wic.p->Release();
            wic.p = nullptr;
        }
        if (SUCCEEDED(init)) CoUninitialize();
    }
#endif
    Bitmap readRaster(const fs::path& path, int edge, DecodeInfo& info, bool square, bool* preview,
                      const CancelCheck& cancel);
};

Decoder::Decoder() = default;
Decoder::~Decoder() = default;

#ifdef SPRIG_WIC
Bitmap Decoder::Backend::readRaster(const fs::path& path, int edge, DecodeInfo& info, bool square,
                                   bool* preview, const CancelCheck& cancel) {
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT iw = 0, ih = 0;
    if (!wic.p || FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
            WICDecodeMetadataCacheOnDemand, &decoder.p)) ||
        FAILED(decoder->GetFrame(0, &frame.p)) ||
        FAILED(frame->GetSize(&iw, &ih)) || !fits(int(iw), int(ih), 200000000)) return {};
    int w = info.width = int(iw), h = info.height = int(ih);
    IWICBitmapSource* source = frame.p;
    // Let capable codecs (e.g. JPEG) skip high frequencies at decode time.
    // The scaler must connect directly to the decoder, before the crop and
    // color converters. Request by the short side to keep panoramas usable.
    ComPtr<IWICBitmapScaler> scaler;
    if (preview && square && std::min(w,h) >= std::max(1024, 2*edge)) {
        ComPtr<IWICBitmapSourceTransform> native;
        const double ratio = double(std::min(192,edge)) / std::min(w,h);
        UINT sw = UINT(std::ceil(iw*ratio)), sh = UINT(std::ceil(ih*ratio));
        if (SUCCEEDED(frame->QueryInterface(IID_PPV_ARGS(&native.p))) &&
            SUCCEEDED(native->GetClosestSize(&sw, &sh)) && sw && sh && sw <= iw/2 && sh <= ih/2 &&
            SUCCEEDED(wic->CreateBitmapScaler(&scaler.p)) &&
            SUCCEEDED(scaler->Initialize(source, sw, sh, WICBitmapInterpolationModeFant))) {
            source = scaler.p;
            w = int(sw); h = int(sh);
            edge = std::min(edge, 256);
            *preview = true;
        }
    }
    ComPtr<IWICBitmapClipper> clip;
    if (square && w != h) {
        const int side = std::min(w, h);
        WICRect rect{(w-side)/2, (h-side)/2, side, side};
        if (FAILED(wic->CreateBitmapClipper(&clip.p)) ||
            FAILED(clip->Initialize(source, &rect))) return {};
        source = clip.p;
        w = h = side;
    }
    const int croppedWidth = w, croppedHeight = h;
    fitEdge(w, h, edge);
    if (!fits(w, h)) return {};

    auto read = [&](IWICBitmapSource* pixels) -> Bitmap {
        if (cancel && cancel()) return {};
        // Sequential strips bound the delay before a superseded decode can stop.
        const int stride = croppedWidth*4;
        const bool direct = w == croppedWidth && h == croppedHeight;
        const int lines = direct && !cancel ? h : std::min(croppedHeight, int(2*MiB / stride));
        auto copy = [&](int y, Bytes& dst) {
            WICRect rect{0, y, croppedWidth, std::min(lines, croppedHeight-y)};
            const auto offset = direct ? std::size_t(y)*stride : 0;
            const UINT size = rect.Height*stride;
            dst.resize(offset+size);
            return SUCCEEDED(pixels->CopyPixels(lines == croppedHeight ? nullptr : &rect,
                                                stride, size, dst.data()+offset));
        };
        if (direct) {
            // Reserve once, but don't touch every page of a photo we may skip.
            Bitmap result{w, h, {}};
            result.rgba.reserve(std::size_t(h)*stride);
            for (int y = 0; y < h; y += lines) {
                if ((cancel && cancel()) || !copy(y, result.rgba)) return {};
            }
            return result;
        }
        // Pull the cropped image in sequential strips. Even a very large WIC
        // source need not be materialized before filtering in linear light.
        Bytes strip;
        return resample(croppedWidth, croppedHeight, w, h, [&](int y) -> const unsigned char* {
            if (cancel && cancel()) return nullptr;
            if (y % lines == 0 && !copy(y, strip)) return nullptr;
            return strip.data() + std::size_t(y % lines)*stride;
        });
    };
    // Only use an embedded profile. Missing, invalid and unsupported profiles
    // must not prevent the regular WIC decoder from showing a photo.
    ComPtr<IWICColorContext> input, srgb;
    ComPtr<IWICColorTransform> transform;
    UINT count = 0;
    WICColorContextType type{};
    if (SUCCEEDED(frame->GetColorContexts(0, nullptr, &count)) && count &&
        SUCCEEDED(wic->CreateColorContext(&input.p)) &&
        SUCCEEDED(frame->GetColorContexts(1, &input.p, &count)) &&
        SUCCEEDED(input->GetType(&type)) && type == WICColorContextProfile &&
        SUCCEEDED(wic->CreateColorContext(&srgb.p)) &&
        SUCCEEDED(srgb->InitializeFromExifColorSpace(1)) &&
        SUCCEEDED(wic->CreateColorTransformer(&transform.p)) &&
        SUCCEEDED(transform->Initialize(source, input.p, srgb.p, GUID_WICPixelFormat32bppRGBA))) {
        if (auto result = read(transform.p)) return result;
        if (cancel && cancel()) return {};
    }
    ComPtr<IWICFormatConverter> rgba;
    if (FAILED(wic->CreateFormatConverter(&rgba.p)) ||
        FAILED(rgba->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    return read(rgba.p);
}
#else
Bitmap Decoder::Backend::readRaster(const fs::path& path, int edge, DecodeInfo& info, bool square,
                                   bool*, const CancelCheck& cancel) {
    auto bytes = readFile(path, maxFileSize);
    if (bytes.empty() || (cancel && cancel())) return {};
    const auto n = int(bytes.size());
    int w = 0, h = 0;
    if (!stbi_info_from_memory(bytes.data(), n, &w, &h, nullptr) || !fits(w, h)) return {};
    stbi_set_flip_vertically_on_load_thread(0);
    Pixels pix(stbi_load_from_memory(bytes.data(), n, &w, &h, nullptr, 4), stbi_image_free);
    if (!pix || !fits(w,h) || (cancel && cancel())) return {};
    Bytes{}.swap(bytes); // Release the compressed file before allocating the output bitmap.
    info.width = w;
    info.height = h;
    return resize(pix.get(), w, h, edge, square, cancel);
}
#endif

Bitmap Decoder::decodeImpl(const std::string& path, int maxEdge, DecodeInfo* info, Mode mode,
                           int orientation, bool* preview, const CancelCheck& cancel) {
    if (info) *info = {};
    if (cancel && cancel()) return {};
    try {
        const auto file = fs::u8path(path);
        std::error_code ec;
        if (maxEdge < 0 || fs::file_size(file, ec) > maxFileSize || ec) return {};
        DecodeInfo details;
        const auto ext = imageExtension(file);
        const bool square = mode == Mode::Thumbnail;
        const bool display = mode == Mode::Display;
        Bitmap bitmap;
        if (ext == "svg") {
            auto data = readFile(file, 8 * MiB);
            if (data.empty() || (cancel && cancel())) return {};
            data.push_back(0);
            bitmap = rasterize(reinterpret_cast<char*>(data.data()), maxEdge, details, square, display);
        }
        else if (ext == "gif") bitmap = readGif(file, maxEdge, details, info && display, square, cancel);
        else {
            if (!backend) backend = std::make_unique<Backend>();
            bitmap = backend->readRaster(file, maxEdge, details, square, preview, cancel);
            if (bitmap) {
                if (orientation < 1 || orientation > 8) orientation = readOrientation(path);
                if (orientation != 1) {
                    bitmap = orient(bitmap, orientation, cancel);
                    if (orientation >= 5) std::swap(details.width, details.height);
                }
            }
        }
        if (cancel && cancel()) return {};
        if (bitmap && info) *info = std::move(details);
        return bitmap;
    } catch (const std::exception&) {
        return {};
    }
}

Bitmap Decoder::decode(const std::string& path, int maxEdge, DecodeInfo* info, bool forDisplay,
                       int orientation, const CancelCheck& cancel) {
    return decodeImpl(path, maxEdge, info, forDisplay ? Mode::Display : Mode::Normal, orientation, nullptr, cancel);
}

Bitmap Decoder::thumbnail(const std::string& path, int edge, bool* preview) {
    if (preview) *preview = false;
    if (edge < 1 || edge > 4096) return {};
    auto tile = decodeImpl(path, edge, nullptr, Mode::Thumbnail, 0, preview);
    if (!tile && preview && *preview) {
        *preview = false;
        return decodeImpl(path, edge, nullptr, Mode::Thumbnail);
    }
    return tile;
}

Bitmap decode(const std::string& path, int maxEdge, DecodeInfo* info, bool forDisplay) {
    return Decoder{}.decode(path, maxEdge, info, forDisplay);
}

Bitmap decodeThumbnail(const std::string& path, int edge, bool* preview) {
    return Decoder{}.thumbnail(path, edge, preview);
}

Bitmap renderIcon(std::string svg, int pixels) {
    if (pixels < 1 || pixels > 768 || svg.empty()) return {};
    DecodeInfo info;
    auto high = rasterize(svg.data(), pixels * 4, info, true);
    if (!high) return {};
    // The toolbar uses exact 4 x 4 coverage, independent of photo filtering.
    auto icon = blank(pixels, pixels);
    for (int y = 0; y < pixels; ++y) for (int x = 0; x < pixels; ++x) {
        unsigned sums[4]{};
        for (int j = 0; j < 4; ++j) {
            auto p = high.rgba.data() + ((4*y+j)*high.width + 4*x)*4;
            for (int i = 0; i < 4; ++i, p += 4) {
                for (int c = 0; c < 3; ++c) sums[c] += p[c] * p[3];
                sums[3] += p[3];
            }
        }
        auto dest = icon.rgba.data() + (y*pixels+x)*4;
        if (sums[3]) for (int c = 0; c < 3; ++c)
            dest[c] = static_cast<unsigned char>((sums[c]+sums[3]/2)/sums[3]);
        dest[3] = static_cast<unsigned char>((sums[3]+8)/16);
    }
    return icon;
}

Bitmap rotated(const Bitmap& image, int turns) {
    try {
        static constexpr int tags[] = {1, 6, 3, 8};
        return orient(image, tags[(turns % 4 + 4) % 4]);
    } catch (const std::exception&) {
        return {};
    }
}

bool savePngCopy(const Bitmap& image, const std::string& path) {
    try {
        const auto file = fs::u8path(path);
        if (!image || !fits(image.width, image.height) || imageExtension(file) != "png" ||
            path.find('\0') != std::string::npos) return false;
        // Require a fresh path atomically, even on runtimes without C11 "x"
        // mode, and even if another process creates it after the save dialog.
#ifdef _WIN32
        if (file.filename().native().find(L':') != std::wstring::npos) return false;
        int fd = -1;
        if (_wsopen_s(&fd, file.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                      _SH_DENYRW, _S_IREAD | _S_IWRITE)) return false;
        auto* output = _fdopen(fd, "wb");
        if (!output) _close(fd);
#else
        int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return false;
        auto* output = fdopen(fd, "wb");
        if (!output) close(fd);
#endif
        if (output) {
            png_image png{};
            png.version = PNG_IMAGE_VERSION;
            png.width = image.width;
            png.height = image.height;
            png.format = PNG_FORMAT_RGBA;
            const bool written = png_image_write_to_stdio(&png, output, 0, image.rgba.data(),
                                                           0, nullptr) != 0;
            png_image_free(&png);
            if (std::fclose(output) == 0 && written) return true;
        }
        std::error_code ec;
        fs::remove(file, ec);
    } catch (const std::exception&) {}
    return false;
}
} // namespace sprig
