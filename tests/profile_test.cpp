// SPDX-License-Identifier: MIT
#include "profile.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
using namespace sprig;

namespace {
struct Temp {
    fs::path root=fs::current_path()/("sprig-profile-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    Temp(){ if(!fs::create_directory(root)) throw std::runtime_error("fixture directory"); }
    ~Temp(){ std::error_code ec; fs::remove_all(root,ec); }
};
void write(const fs::path& p,const std::string& s) {
    std::ofstream f(p,std::ios::binary);
    f<<s;
    assert(f);
}
}

int main(){
    Temp temp;
    const auto portable=temp.root/fs::u8path("随身相册");
    const auto expected=portable/"SprigData";
    assert(createProfileDirectory(portable)==expected.u8string());
    assert(fs::is_directory(expected) && fs::is_empty(expected));
    const auto blocked=temp.root/"blocked";
    fs::create_directories(blocked);
    write(blocked/"SprigData","do not replace");
    assert(createProfileDirectory(blocked).empty() && fs::is_regular_file(blocked/"SprigData"));
    assert(createProfileDirectory({}).empty() && createProfileDirectory("relative").empty());

    Preferences opts;
    assert(!opts.load(expected) && opts.railWidth==240);
    assert(!opts.showNames && !opts.grouped && !opts.timeline && !opts.sidebarTree);
    assert(opts.tile==198);
    assert(opts.volume==70 && !opts.muted);
    opts.volume=41;
    opts.muted=true;
    opts.setTile(500);
    assert(opts.tile==384);
    opts.collapsed=true;
    opts.railWidth=306;
    opts.showNames=opts.grouped=opts.timeline=opts.dark=opts.sidebarTree=true;
    opts.position(22,false)={-1,0,.8125f};
    constexpr std::uint64_t pathKey=0xfedcba9876543210ULL;
    opts.position(17,false)={8,pathKey,.33333334f};
    opts.order={SortKey::Name,true};
    assert(opts.position(17,false).index==-1);
    opts.position(17,false)={21,321,-.6875f};
    opts.position(0,true)={11,222,.5f};
    opts.position(0,false)={18,543,.25f};
    assert(opts.save(expected));
    opts.tile=88;
    assert(opts.save(expected));
    assert(createProfileDirectory(portable)==expected.u8string());
    Preferences restored;
    assert(restored.load(expected) && restored.tile==88 && restored.showNames && restored.dark);
    assert(restored.volume==41 && restored.muted);
    assert(restored.grouped && restored.timeline && restored.sidebarTree);
    assert(restored.order.key==SortKey::Name && restored.order.ascending && restored.collapsed && restored.railWidth==306);
    assert(restored.position(17,false).offset==-.6875f);
    assert(restored.position(0,true).index==11 && restored.position(0,false).index==18);
    restored.order={};
    assert(restored.position(22,false).offset==.8125f);
    const auto anchor=restored.position(17,false);
    assert(anchor.index==8 && anchor.pathKey==pathKey && anchor.offset==.33333334f);
    restored.forgetAlbum(17);
    assert(restored.position(17,false).index==-1);
    restored.order={SortKey::Name,true};
    assert(restored.position(17,false).index==-1 && restored.position(0,true).index==11);
    write(expected/"settings.ini","-1 0 1 1 500\n1 1 1 1\n");
    assert(restored.load(expected) && restored.position(0,false).index==-1 && restored.dark && restored.railWidth==340);
    assert(restored.tile==32 && !restored.sidebarTree);
    write(expected/"settings.ini","88 0 1 1 42\n1 1 1 1\n0 3 13 12 1.5\n0 3 20\nsidebarTree 1\n42 3 -1 0 .25\n");
    assert(restored.load(expected) && restored.position(0,false).index==-1 && restored.railWidth==196);
    assert(restored.sidebarTree && restored.position(42,false).offset==.25f);
    write(expected/"settings.ini","99 1 0 0 250\n0 1");
    assert(!restored.load(expected) && restored.tile==88 && restored.dark);

    std::cout<<"Portable profiles and preferences passed\n";
}
