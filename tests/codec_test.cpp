// SPDX-License-Identifier: MIT
#include "codec.hpp"
#include "editor.hpp"
#include "exif.hpp"
#include "resample.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <thread>

#if defined(_WIN32) && !defined(SPRIG_TEST_PORTABLE_CODEC)
#include <objbase.h>
#include <wincodec.h>
#endif

namespace fs = std::filesystem;
using namespace sprig;

static void testDecoderLifetime(const std::string& path) {
    std::thread workers[4];
    for (auto& worker : workers) worker = std::thread([&] {
        {
            Decoder decoder;
            assert(decoder.thumbnail(path, 72));
            assert(decoder.decode(path, 256));
        }
#if defined(_WIN32) && !defined(SPRIG_TEST_PORTABLE_CODEC)
        // Checking join alone misses exceptions swallowed during thread detach.
        // A surviving WIC apartment would prevent switching to STA here.
        assert(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK);
        assert(decodeThumbnail(path, 72));
        // A one-shot decode must leave the caller's COM initialization intact.
        assert(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_FALSE);
        CoUninitialize();
        CoUninitialize();
#endif
    });
    for (auto& worker : workers) worker.join();
}

static void testTransfer() {
    // Compare every possible two-row gray average against the reference
    // sRGB curve, including the dark tones where the curve is steepest.
    constexpr int n=256*256;
    std::vector<unsigned char> pixels(n*2*4,255);
    for(int i=0;i<n;++i){
        pixels[4*i]=static_cast<unsigned char>(i/256);
        pixels[4*(i+n)]=static_cast<unsigned char>(i%256);
    }
    auto result=resample(n,2,n,1,[&](int y){return pixels.data()+y*n*4;});
    assert(result);
    auto linear=[](int c){
        const double s=c/255.;
        return s<=.04045?s/12.92:std::pow((s+.055)/1.055,2.4);
    };
    for(int i=0;i<n;++i){
        const double v=(linear(i/256)+linear(i%256))*.5;
        const double s=v<=.0031308?12.92*v:1.055*std::pow(v,1./2.4)-.055;
        assert(std::abs(result.rgba[4*i]-std::lround(255*s))<=1);
        if(i/256==i%256) assert(result.rgba[4*i]==i/256);
    }
}

#if defined(_WIN32) && !defined(SPRIG_TEST_PORTABLE_CODEC)
static void testQuickView(const fs::path& path) {
    // Generate a 12 MP JPEG in the temporary test directory. The blue
    // and red ends distinguish a complete first view from a cropped tile.
    constexpr UINT w=4096,h=3072;
    assert(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)));
    IWICImagingFactory* factory=nullptr;
    IWICStream* stream=nullptr;
    IWICBitmapEncoder* encoder=nullptr;
    IWICBitmapFrameEncode* frame=nullptr;
    assert(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))));
    assert(SUCCEEDED(factory->CreateStream(&stream)));
    assert(SUCCEEDED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE)));
    assert(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg,nullptr,&encoder)));
    assert(SUCCEEDED(encoder->Initialize(stream,WICBitmapEncoderNoCache)));
    assert(SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr)));
    assert(SUCCEEDED(frame->Initialize(nullptr)));
    assert(SUCCEEDED(frame->SetSize(w,h)));
    auto format=GUID_WICPixelFormat24bppBGR;
    assert(SUCCEEDED(frame->SetPixelFormat(&format)) && format==GUID_WICPixelFormat24bppBGR);
    std::vector<BYTE> stripe(32*w*3);
    for(UINT i=0;i<w*32;++i)
        stripe[i*3+(i%w<w/10?0:i%w>w*9/10?2:1)]=255;
    for(UINT y=0;y<h;y+=32)
        assert(SUCCEEDED(frame->WritePixels(32,w*3,UINT(stripe.size()),stripe.data())));
    assert(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
    frame->Release();
    encoder->Release();
    stream->Release();
    factory->Release();
    CoUninitialize();

    Decoder decoder;
    DecodeInfo info;
    auto quick=decoder.quickView(path.u8string(),info);
    assert(quick && quick.width<=int(w/2) && quick.width*3==quick.height*4);
    assert(info.width==int(w) && info.height==int(h));
    assert(quick.rgba[2]>240 && quick.rgba[quick.rgba.size()-4]>240);
    int checks=0;
    auto cancelled=decoder.decode(path.u8string(),2056,&info,true,[&]{return ++checks>=5;});
    assert(!cancelled && !info.width && !info.height);
    auto final=decoder.decode(path.u8string(),8192,&info,true);
    assert(final && final.width==int(w) && final.height==int(h));
    assert(fs::remove(path));
}
#endif

static void testFiltering(const fs::path& path) {
    // Several sequential WIC reads and a non-integral reduction. Opaque
    // black and white average to 188 in sRGB, not the encoded midpoint.
    constexpr int n = 1024;
    Bitmap source{n, n, std::vector<unsigned char>(n*n*4)};
    for (int y=0; y<n; ++y) for (int x=0; x<n; ++x) {
        auto p = source.rgba.data() + (y*n+x)*4;
        if (x < n/2) {
            p[0] = p[1] = p[2] = ((x+y)%2)*255;
            p[3] = 255;
        } else {
            p[0] = p[3] = (y%2)*255;
            p[2] = 255-p[3]; // Invisible blue next to opaque red.
        }
    }
    assert(savePngCopy(source, path.u8string()));
    auto tile = decodeThumbnail(path.u8string(), 97);
    assert(tile && tile.width==97 && tile.height==97);
    for (int y=5; y<92; ++y) {
        auto p = tile.rgba.data() + (y*97+21)*4;
        assert(std::abs(p[0]-188)<=1 && p[0]==p[1] && p[0]==p[2] && p[3]==255);
        auto q = tile.rgba.data() + (y*97+73)*4;
        assert(q[0]==255 && q[1]==0 && q[2]==0 && std::abs(q[3]-128)<=1);
    }
    fs::remove(path);
    const unsigned char color[] = {43, 95, 137, 121};
    auto flat = resample(1,63,1,7,[&](int){ return color; });
    for (int i=0; i<7; ++i) assert(std::equal(color,color+4,flat.rgba.data()+i*4));
    auto row = [&](int y){ return source.rgba.data()+n*4*y; };
    assert(resample(n,n,n,n,row).rgba==source.rgba);
    assert(!resample(n,n,5,5,[&](int y){ return y==20?nullptr:row(y); }));
    // Panning through a magnified view must not change its sampling phase.
    LanczosAxis all(13,101,0,101), partial(13,101,7,60);
    for (int i=0; i<60; ++i) {
        auto a=all.spans[i+7], b=partial.spans[i];
        assert(a.first==b.first && a.count==b.count && b.count<=6);
        assert(std::equal(all.weights.data()+a.offset,all.weights.data()+a.offset+a.count,
                          partial.weights.data()+b.offset));
    }
}

static void testEditor() {
    const Bitmap original{3, 2, {
        0,0,0,255, 30,0,0,255, 60,0,0,255,
        90,0,0,255, 120,0,0,255, 150,0,0,255,
    }};
    Editor edit;
    assert(!edit.rotate(1) && !edit.undo() && !edit.redo());
    edit.reset(original);
    assert(!edit.dirty());
    assert(edit.rotate(1));
    assert(edit.image().width == 2 && edit.image().height == 3);
    assert(edit.image().rgba[0] == 90 && edit.image().rgba[4] == 0);
    assert(edit.rotate(-1));
    assert(edit.image().rgba == original.rgba);
    assert(!edit.crop(-1,0,2,2) && !edit.crop(0,0,4,1));
    assert(edit.crop(1,0,2,2));
    assert(edit.image().rgba[0] == 30 && edit.image().rgba[12] == 150);
    assert(edit.undo() && edit.image().rgba == original.rgba && edit.canRedo());
    assert(edit.redo() && edit.image().width == 2 && edit.undo());

    assert(edit.beginStroke(.5f,.5f,1,0x82e32c,false));
    assert(edit.strokeTo(2.5f,.5f));
    edit.endStroke();
    assert(!edit.strokeTo(0,0) && !edit.canRedo());
    for (int i = 0; i < 3; ++i) {
        assert(edit.image().rgba[i*4] == 0x82 && edit.image().rgba[i*4+1] == 0xe3 &&
               edit.image().rgba[i*4+2] == 0x2c && edit.image().rgba[i*4+3] == 255);
    }
    assert(edit.undo() && edit.image().rgba == original.rgba);
    assert(edit.beginStroke(1,1,9,0,true));
    edit.endStroke();
    for (int i = 0; i < 6; ++i) assert(edit.image().rgba[i*4] == 75);
    assert(edit.undo() && edit.undo() && edit.undo() && !edit.dirty());
    for (int i = 0; i < 40; ++i) assert(edit.rotate(1));
    for (int i = 0; i < 32; ++i) assert(edit.undo());
    assert(!edit.canUndo() && edit.dirty());
    edit.reset();
    assert(!edit.dirty() && !edit.canRedo() && !edit.image());
}

static void testAnimation(const fs::path& file) {
    // 1 x 1 red, then blue, with 80 ms and 120 ms delays.
    unsigned char gif[] = {
        'G','I','F','8','9','a', 1,0,1,0, 0x80,0,0, 255,0,0, 0,0,255,
        0x21,0xf9,4,0x0c,8,0,0,0, 0x2c,0,0,0,0,1,0,1,0,0, 2,2,0x44,1,0,
        0x21,0xf9,4,0,12,0,0,0, 0x2c,0,0,0,0,1,0,1,0,0, 2,2,0x4c,1,0,0x3b
    };
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<char*>(gif), sizeof(gif));
    DecodeInfo info;
    auto first = decode(file.u8string(), 0, &info, true);
    assert(first && first.rgba[0] == 255 && first.rgba[2] == 0);
    assert(info.extraFrames.size() == 1 && info.extraFrames[0].rgba[2] == 255);
    assert(info.delays.size() == 2 && info.delays[0] == 80 && info.delays[1] == 120);
    assert(decode(file.u8string(), 128, &info) && info.extraFrames.empty());
    gif[6] = gif[7] = gif[8] = gif[9] = 0xff;
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<char*>(gif), sizeof(gif));
    assert(!decode(file.u8string(), 128, &info, true));
    assert(info.width == 0 && info.delays.empty());
    fs::remove(file);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    testEditor();
    testTransfer();
    const auto dir = fs::temp_directory_path() / fs::u8path("sprig-图像-" + std::to_string(std::random_device{}()));
    assert(fs::create_directory(dir));
    const auto path = dir / fs::u8path("枝头.png");
    testFiltering(path);
    const auto input = dir / fs::u8path("图 片.JPG");
#if defined(_WIN32) && !defined(SPRIG_TEST_PORTABLE_CODEC)
    testQuickView(dir / "preview.jpg");
#endif
    fs::copy_file(fs::u8path(argv[1]), input);
    testDecoderLifetime(input.u8string());
    DecodeInfo info;
    Decoder decoder;
    assert(!decoder.quickView(input.u8string(),info) && !info.width);
    assert(!decoder.decode(input.u8string(),8192,&info,true,[]{return true;}));
    auto thumb = decode(input.u8string(), 120, &info);
    assert(thumb && thumb.width == 80 && thumb.height == 120);
    assert(info.width == 320 && info.height == 480);
    auto full = decode(input.u8string(), 0);
    assert(full && full.width == 320 && full.height == 480);
    auto square = decodeThumbnail(input.u8string(), 300);
    assert(square && square.width == 300 && square.height == 300);
    bool previewOnly = true;
    auto smallTile = decodeThumbnail(input.u8string(), 300, &previewOnly);
    assert(!previewOnly && smallTile.rgba==square.rgba);
    auto native = decodeThumbnail(input.u8string(), 512);
    assert(native && native.width == 320 && native.height == 320);
    assert(std::equal(native.rgba.begin(), native.rgba.end(), full.rgba.begin()+80*320*4));
    assert(!savePngCopy(full, input.u8string()));
    assert(readExif(input.u8string()).orientation == 6);
    full.rgba[3] = 127;
    assert(savePngCopy(full, path.u8string()));
    assert(!savePngCopy(thumb, path.u8string()));
    assert(decode(path.u8string()).rgba == full.rgba);
    assert(readExif(path.u8string()).fields.empty());
    fs::remove(input);
    fs::remove(path);
    assert(!decode(path.u8string()));
    // A 10:1 panorama with two colored stripes in the center square. Scaling
    // by longest edge would leave just 8 pixels for the tile's height.
    for (bool portrait : {false, true}) {
        const int w = portrait ? 120 : 1200, h = portrait ? 1200 : 120;
        Bitmap wide{w, h, std::vector<unsigned char>(w*h*4, 255)};
        for (int y=0; y<h; ++y) for (int x=0; x<w; ++x) {
            const int v=portrait?y:x;
            if(v>=540 && v<660) wide.rgba[4*(y*w+x)+(v<600?0:2)]=0;
        }
        assert(savePngCopy(wide, path.u8string()));
        auto sample = decodeThumbnail(path.u8string(), 80);
        assert(sample && sample.width == 80 && sample.height == 80);
        assert(sample.rgba[0] == 0 && sample.rgba[2] == 255);
        assert(sample.rgba[sample.rgba.size()-4] == 255 && sample.rgba[sample.rgba.size()-2] == 0);
        fs::remove(path);
    }
    // An existing file must never be replaced, even if two writes race.
    bool a = false, b = false;
    std::thread one([&]{ a = savePngCopy(full, path.u8string()); });
    std::thread two([&]{ b = savePngCopy(thumb, path.u8string()); });
    one.join();
    two.join();
    assert(a != b && decode(path.u8string()).rgba == (a ? full.rgba : thumb.rgba));
    fs::remove(path);
    const auto svg = dir / "vector.svg";
    std::ofstream(svg) << R"(<svg width="40" height="16"><rect width="40" height="16" fill="#00ff00"/></svg>)";
    auto icon = decode(svg.u8string(), 20);
    assert(icon && icon.width == 20 && icon.height == 8 && icon.rgba[1] == 255);
    auto vectorTile = decodeThumbnail(svg.u8string(), 112);
    assert(vectorTile && vectorTile.width == 112 && vectorTile.height == 112 && vectorTile.rgba[1] == 255);
    auto vectorView = decode(svg.u8string(), 8192, &info, true);
    assert(vectorView && info.vectorImage && info.width==40 && info.height==16);
    assert(vectorView.width==2048 && vectorView.height==819);
    auto symbol = renderIcon(R"(<svg width="24" height="24"><circle fill="#ffffff" cx="12" cy="12" r="8"/></svg>)", 23);
    assert(symbol && symbol.width == 23 && symbol.height == 23 && !symbol.rgba[3]);
    assert(symbol.rgba[4*(11*23+11)+3] == 255);
    bool antialiased = false;
    for (std::size_t i=3; i<symbol.rgba.size(); i+=4)
        if (symbol.rgba[i] > 0 && symbol.rgba[i] < 255) antialiased = true;
    assert(antialiased && !renderIcon("", 32) && !decodeThumbnail(svg.u8string(), 0));
    std::ofstream(svg) << R"(<svg width="25000" height="20000"><rect width="25000" height="20000"/></svg>)";
    assert(!decode(svg.u8string()));
    auto preview = decode(svg.u8string(), 200, &info);
    assert(preview && preview.width == 200 && preview.height == 160 &&
           info.width == 25000 && info.height == 20000);
    std::ofstream(svg) << "invalid";
    assert(!decode(svg.u8string(), 20));
    fs::remove(svg);
    testAnimation(dir / "animation.gif");
    assert(fs::remove(dir));
    std::cout << "Photo codecs, orientation, PNG copies, animation, and editor passed\n";
}
