// SPDX-License-Identifier: MIT
#include "library.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace fs=std::filesystem;
using namespace sprig;
using namespace std::chrono_literals;

namespace {
struct Temp {
    fs::path root=fs::current_path()/("sprig-profile-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    Temp(){ if(!fs::create_directory(root)) throw std::runtime_error("fixture directory"); }
    ~Temp(){ std::error_code ec; fs::remove_all(root,ec); }
};
void idle(Library& lib) {
    auto until=std::chrono::steady_clock::now()+8s;
    while(std::chrono::steady_clock::now()<until){
        if(lib.poll() && lib.ready && !lib.busy) {
            if(!lib.message.empty()) throw std::runtime_error(lib.message);
            return;
        }
        std::this_thread::sleep_for(4ms);
    }
    throw std::runtime_error("profile index timed out");
}
void write(const fs::path& p,const std::string& s) {
    std::ofstream f(p,std::ios::binary);
    f<<s;
    assert(f);
}
}

int main(){
    Temp temp;
    const auto portable=temp.root/fs::u8path("随身相册");
    const auto user=temp.root/"user-data";
    const auto expected=portable/"SprigData";
    auto first=chooseProfile(portable);
    assert(first.folder==expected.u8string() && !first.legacy && fs::is_directory(expected));

    // Older Sprig installations used per-user data and a 4-field INI file.
    fs::create_directories(user);
    write(user/"neo.ini","120 0 1 1\n");
    fs::create_directories(portable/"Sprig-NEO-data");
    write(portable/"Sprig-NEO-data"/"neo.ini","300 0 1 1\n");
    assert(chooseProfile(portable).folder==expected.u8string());
    assert(!fs::exists(expected/"neo.ini"));
    const auto blocked=temp.root/"blocked";
    fs::create_directories(blocked);
    write(blocked/"SprigData","do not replace");
    assert(chooseProfile(blocked).folder.empty() && fs::is_regular_file(blocked/"SprigData"));
    assert(chooseProfile({}).folder.empty() && chooseProfile("relative").folder.empty());
    Preferences opts;
    assert(!opts.sidebarTree);
    opts.showNames=opts.sidebarTree=true;
    assert(opts.load(user) && !opts.grouped && opts.timeline && opts.collapsed && opts.tile==120);
    assert(!opts.showNames && !opts.dark && !opts.order.ascending && opts.order.key==SortKey::Modified);
    assert(!opts.sidebarTree);
    opts.showNames=opts.dark=opts.sidebarTree=true;
    opts.position(17,false)={8,Photo{"sample.jpg"}.pathKey(),.33333334f};
    opts.order={SortKey::Name,true};
    assert(opts.position(17,false).index==-1);
    opts.position(17,false)={21,321,-.6875f};
    opts.position(0,true)={11,222,.5f};
    opts.position(0,false)={18,543,.25f};
    assert(opts.save(expected));
    opts.tile=88;
    assert(opts.save(expected));
    assert(chooseProfile(portable).folder==expected.u8string());
    Preferences restored;
    assert(restored.load(expected) && restored.tile==88 && restored.showNames && restored.dark);
    assert(restored.sidebarTree);
    assert(restored.order.key==SortKey::Name && restored.order.ascending && restored.collapsed);
    assert(restored.position(17,false).offset==-.6875f);
    assert(restored.position(0,true).index==11 && restored.position(0,false).index==18);
    restored.order={};
    const auto anchor=restored.position(17,false);
    assert(anchor.index==8 && anchor.pathKey==Photo{"sample.jpg"}.pathKey() && anchor.offset==.33333334f);
    restored.forgetAlbum(17);
    assert(restored.position(17,false).index==-1);
    restored.order={SortKey::Name,true};
    assert(restored.position(17,false).index==-1 && restored.position(0,true).index==11);
    restored.sidebarTree=false;
    assert(restored.save(expected));
    restored.sidebarTree=true;
    assert(restored.load(expected) && !restored.sidebarTree && restored.position(0,true).index==11);
    write(expected/"neo.ini","88 0 1 1\n1 1 1 1\n0 3 13 12 .5\n");
    restored.sidebarTree=true;
    assert(restored.load(expected) && !restored.sidebarTree && restored.position(0,false).index==13);
    write(expected/"neo.ini","88 0 1 1\n1 1 1 1\n");
    assert(restored.load(expected) && restored.position(0,false).index==-1 && restored.dark);
    write(expected/"neo.ini","88 0 1 1\n1 1 1 1\n0 3 13 12 1.5\n0 3 20\nsidebarTree 1\n");
    assert(restored.load(expected) && restored.sidebarTree && restored.position(0,false).index==-1);
    write(expected/"neo.ini","99 1 0 0\n0 1");
    assert(!restored.load(expected) && restored.tile==88 && restored.dark);

    // The earlier Zhitou-1 format has quoted UTF-8 paths, including spaces.
    const auto old=temp.root/"older";
    const auto cache=old/"SprigData"/"zhitou.cache";
    const auto dir=temp.root/fs::u8path("山与海 2026");
    const auto child=dir/fs::u8path("小径");
    const auto disk=temp.root/"offline";
    const auto photo=child/fs::u8path("晨雾 2.jpg");
    const auto star=disk/fs::u8path("日落.png");
    fs::create_directories(cache.parent_path());
    write(old/"zhitou.cache","Zhitou-1 2 1 1\nend\n");
    assert(!chooseProfile(old).legacy);
    fs::create_directories(child);
    write(photo,"jpg");
    write(child/fs::u8path("晨雾 10.jpg"),"jpeg");
    std::ostringstream data;
    data<<"Zhitou-1 2 1 1\n";
    for(auto& root:{child,dir,dir,disk}) data<<"folder "<<std::quoted(root.u8string())<<'\n';
    for(auto& path:{photo,star,temp.root/"outside.jpg"}) data<<"favorite "<<std::quoted(path.u8string())<<'\n';
    write(cache,data.str());
    assert(!chooseProfile(old).legacy); // No 'end'. Do not import a partial file.
    write(cache,"Zhitou-1 3 0 0\nfolder \"../missing\"\nend\n");
    assert(!chooseProfile(old).legacy);
    data<<"end\n";
    write(cache,data.str());
    auto chosen=chooseProfile(old);
    auto legacy=chosen.legacy;
    assert(legacy && legacy->prefs.order.key==SortKey::Name && legacy->prefs.order.ascending);
    assert(legacy->prefs.dark && legacy->prefs.tile==212 && legacy->prefs.showNames);
    {
        Library album(chosen.folder,{},legacy);
        album.filter(0,false,{},legacy->prefs.order);
        idle(album);
        assert(album.folders().size()==3 && album.photos().size()==3);
        assert(album.photos()[0].path==star.u8string() && album.photos()[0].favorite);
        assert(album.photos()[1].path==photo.u8string() && album.photos()[1].favorite);
        assert(album.photos()[1].root==album.folders().front().id);
        assert(album.photos()[1].bytes==3 && album.photos()[1].day.size()==10);
        assert(!album.photos()[2].favorite);
        album.favorite(photo.u8string());
        idle(album);
        assert(!album.photos()[1].favorite);
    }
    fs::create_directories(disk);
    write(star,"png");
    auto again=chooseProfile(old);
    assert(!again.legacy && again.folder==chosen.folder);
    {
        Library album(again.folder);
        album.filter(0,true,{});
        idle(album);
        assert(album.photos().size()==1 && album.photos().front().path==star.u8string());
        assert(album.photos().front().bytes==3 && album.photos().front().day.size()==10);
    }
    std::ifstream check(cache,std::ios::binary);
    assert(std::string(std::istreambuf_iterator<char>(check),{})==data.str());
    std::cout<<"Portable profiles, preferences and legacy favorites passed\n";
}
