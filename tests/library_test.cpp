// SPDX-License-Identifier: MIT
#include "library.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using sprig::Library;

namespace {
struct Fixture {
    fs::path base = fs::current_path() / ("sprig-index-test-" +
        std::to_string(Clock::now().time_since_epoch().count()));
    Fixture() {
        if (!fs::create_directory(base)) throw std::runtime_error("Cannot create isolated fixture");
    }
    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(base, ignored);
    }
};
void write(const fs::path& path, const char* bytes = "") {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    if (!file) throw std::runtime_error("Cannot write fixture");
}
template<class Predicate>
void waitFor(Library& lib, const char* stage, Predicate ready) {
    auto deadline = Clock::now() + 10s;
    std::string notice;
    while (Clock::now() < deadline) {
        if (lib.poll()) {
            if (!lib.message.empty()) notice = lib.message;
            if (ready()) return;
        }
        std::this_thread::sleep_for(5ms);
    }
    std::cerr << stage << " timed out. folders=" << lib.folders().size()
              << " rows=" << lib.photos().size() << " busy=" << lib.busy << " " << notice << '\n';
    throw std::runtime_error(stage);
}
void filter(Library& lib, int id, bool favorites, const std::string& query, sprig::Order order = {}) {
    auto previous = lib.revision;
    lib.filter(id, favorites, query, order);
    waitFor(lib, "filter", [&]{ return lib.revision > previous; });
}

void subfolders(const fs::path& base) {
    using sprig::Subfolders;
    const auto profile=(base/"scope-profile").u8string();
    const auto parent=base/fs::u8path("旅 行");
    const auto child=parent/fs::u8path("杭州");
    const auto deep=parent/fs::u8path("苏州/夜景");
    const auto star=child/"a.jpg";
    fs::create_directories(child);
    fs::create_directories(deep);
    fs::create_directories(parent/"empty");
    fs::create_directories(parent/".hidden");
    write(parent/"cover.jpg");
    write(star);
    write(deep/"b.jpg");
    write(parent/".hidden"/"ignored.png");
    write(parent/"empty"/"readme.txt");
    int mainId=0, childId=0;
    {
        Library lib(profile);
        lib.inspect({parent.u8string(),parent.u8string()});
        waitFor(lib,"inspect before adding",[&]{return !lib.choices.empty();});
        assert(lib.choices.size()==1 && lib.choices.front().size()==1 && lib.folders().empty());
        lib.add(lib.choices.front().front(),Subfolders::Include);
        lib.choices.pop_front();
        waitFor(lib,"merged",[&]{return !lib.busy && lib.photos().size()==3;});
        assert(lib.folders().size()==1 && lib.folders()[0].recursive);
        mainId=lib.folders()[0].id;
        lib.favorite(fs::canonical(star).u8string());
        filter(lib,0,true,"");
        assert(lib.photos().size()==1);
        lib.setAlbumName(mainId,"自定义");
        lib.setRecursive(mainId,false);
        waitFor(lib,"narrow",[&]{return !lib.busy && !lib.folders()[0].recursive;});
        assert(lib.photos().empty());
        filter(lib,0,false,"");
        assert(lib.photos().size()==1 && lib.photos()[0].name=="cover.jpg");
    }
    {
        Library lib(profile);
        waitFor(lib,"persistent local scope",[&]{return lib.ready && !lib.busy;});
        assert(lib.photos().size()==1 && !lib.folders()[0].recursive);
        lib.setRecursive(mainId,true);
        waitFor(lib,"expand",[&]{return !lib.busy && lib.photos().size()==3;});
        filter(lib,mainId,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].name=="a.jpg");
        lib.setRecursive(mainId,false);
        lib.add(parent.u8string(),Subfolders::Separate);
        waitFor(lib,"separate albums",[&]{return !lib.busy && lib.folders().size()==3;});
        assert(lib.folders()[0].name=="自定义" && lib.folders()[0].id==mainId);
        assert(lib.folders()[0].hasAlbumBelow(lib.folders()));
        for(auto& folder:lib.folders()){
            assert(!folder.recursive);
            if(folder.name=="杭州") childId=folder.id;
        }
        assert(childId>0);
        filter(lib,childId,false,"");
        assert(lib.photos().size()==1 && lib.photos().front().favorite);
        lib.setRecursive(mainId,true);
        waitFor(lib,"reject conflicting scope",[&]{return !lib.message.empty();});
        assert(!lib.folders().front().recursive);
        filter(lib,0,false,"");
        assert(lib.photos().size()==3);
        lib.add(parent.u8string(),Subfolders::Separate);
        waitFor(lib,"repeat split",[&]{return !lib.busy && !lib.message.empty();});
        assert(lib.folders().size()==3 && lib.photos().size()==3);
        fs::create_directories(parent/"later");
        write(parent/"later"/"later.png");
        write(child/"next.bmp");
        lib.refresh();
        waitFor(lib,"shallow refresh",[&]{return !lib.busy && lib.photos().size()==4;});
        assert(lib.folders().size()==3);
        for(auto& p:lib.photos()) assert(p.name!="later.png");
        lib.remove(mainId);
        waitFor(lib,"independent removal",[&]{return lib.folders().size()==2;});
        assert(lib.photos().size()==3 && fs::exists(parent/"cover.jpg"));
        lib.add(parent.u8string(),Subfolders::Ignore);
        waitFor(lib,"local parent of existing albums",[&]{return !lib.busy && lib.folders().size()==3;});
        assert(lib.photos().size()==4);
    }
    {
        Library lib(profile);
        waitFor(lib,"independent restart",[&]{return lib.ready && !lib.busy;});
        assert(lib.folders().size()==3 && lib.photos().size()==4);
        filter(lib,childId,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].name=="a.jpg");
        lib.inspect({(parent/"later").u8string()});
        waitFor(lib,"leaf without prompt",[&]{return !lib.busy && lib.folders().size()==4;});
        assert(lib.choices.empty());
    }
}

void bulkImport(const fs::path& base) {
    const auto root = base/"many";
    const auto data = root/"SprigData";
    constexpr int albums = 128;
    for (int i = 0; i < albums; ++i) {
        const auto dir = root/std::to_string(i)/"same";
        fs::create_directories(dir);
        for (int j = 0; j < 8; ++j) write(dir/(std::to_string(j)+".jpg"));
    }
    fs::create_directories(data/"thumbs-v2");
    write(data/"thumbs-v2"/"cached.jpg");
    Library lib(data.u8string());
    lib.pause(true);
    lib.add(root.u8string(), sprig::Subfolders::Separate);
    waitFor(lib, "paused discovery", [&]{ return lib.paused && lib.discovering; });
    assert(lib.folders().empty());
    lib.pause(false);
    waitFor(lib, "bulk import", [&]{ return !lib.busy && !lib.paused; });
    assert(lib.folders().size() == albums && lib.photos().size() == albums*8);
    for (const auto& f : lib.folders()) assert(f.name == "same" && !f.recursive);
    const auto last = lib.folders().back();
    filter(lib, last.id, false, {});
    assert(lib.photos().size() == 8);
    for (const auto& photo : lib.photos()) assert(photo.root == last.id);
    lib.add(root.u8string(), sprig::Subfolders::Separate);
    waitFor(lib, "bulk reimport", [&]{ return !lib.busy && !lib.message.empty(); });
    assert(lib.folders().size() == albums && lib.photos().size() == 8);
    lib.remove(lib.folders().front().id);
    lib.refresh();
    waitFor(lib, "after bulk refresh", [&]{ return !lib.busy && lib.folders().size() == albums-1; });
    assert(lib.photos().size() == 8 && lib.photos().front().root == last.id);
}
}

int main() {
    Fixture fixture;
    subfolders(fixture.base);
    bulkImport(fixture.base);
    const auto profile = (fixture.base / fs::u8path("数据")).u8string();
    const auto trip = fixture.base / fs::u8path("旅行");
    const auto other = fixture.base / fs::u8path("旅行手记");
    const auto nested = trip / fs::u8path("华东/上海");
    const auto offline = fixture.base / "offline";
    const auto cover = trip / fs::u8path("封面.png");
    const auto path = nested / fs::u8path("照片_107.JpG");
    fs::create_directories(nested);
    fs::create_directories(other);
    fs::create_directories(trip / ".private");
    constexpr int count = 160;
    for (int i = 0; i < count; ++i)
        write(nested / fs::u8path("照片_" + std::to_string(i) + ".JpG"));
    write(cover, "cover");
    fs::last_write_time(cover, fs::file_time_type::clock::now() - 24h * 10);
    write(trip / ".private" / "x.png");
    write(trip / "hidden.jpg.bak");
    write(trip / "notes.txt");
    write(other / fs::u8path("猫.webp"));
    std::error_code ec;
    fs::create_directory_symlink(trip, nested / "loop", ec); // May require OS privileges.
    int id = 0;
    std::string date;
    {
        std::atomic<int> replies{0};
        Library lib(profile, [&]{ ++replies; });
        lib.pause(true);
        lib.add(trip.u8string());
        waitFor(lib, "paused import", [&]{ return lib.paused && lib.busy && lib.added; });
        assert(lib.ready && lib.photos().empty());
        id = lib.added;
        const int before = replies;
        lib.pause(false);
        waitFor(lib, "first pass", [&]{ return !lib.busy && lib.photos().size() == count+1; });
        assert(replies - before >= 2); // unpause, initial batch (completion may have just been posted)
        assert(lib.folders().front().id == id && lib.folders().front().name == "旅行");
        assert(lib.photos().back().name == "封面.png" && lib.photos().back().bytes == 5);
        assert(lib.photos().front().modified > lib.photos().back().modified);
        date = lib.photos().back().day;
        assert(date.size() == 10 && date[4] == '-');
        lib.add(nested.u8string());
        waitFor(lib, "nested overlap", [&]{ return lib.added == id && !lib.message.empty(); });
        lib.add(fixture.base.u8string());
        waitFor(lib, "parent overlap", [&]{ return !lib.added && !lib.message.empty(); });
        assert(lib.folders().size() == 1);
        lib.add(other.u8string());
        waitFor(lib, "second root", [&]{ return !lib.busy && lib.photos().size() == count+2; });
        assert(lib.folders().size() == 2);
        auto snapshot = lib.snapshot();
        using sprig::SortKey;
        filter(lib, 0, false, "", {SortKey::Modified, true});
        assert(lib.photos().front().name == "封面.png");
        for (int i=0; i<int(snapshot->size()); ++i)
            assert(lib.photos()[i].path == (*snapshot)[snapshot->size()-1-i].path);
        filter(lib, id, false, "照片_", {SortKey::Name, true});
        assert(lib.photos().size() == count);
        for(int i=0; i<count; ++i)
            assert(lib.photos()[i].name == "照片_"+std::to_string(i)+".JpG");
        filter(lib, id, false, "照片_", {SortKey::Name, false});
        for(int i=0; i<count; ++i)
            assert(lib.photos()[i].name == "照片_"+std::to_string(count-i-1)+".JpG");
        lib.filter(0, true, "no results");
        lib.filter(0, false, "notes");
        filter(lib, id, false, date);
        assert(lib.photos().size() == 1 && lib.photos()[0].name == "封面.png");
        assert(snapshot->size() == count+2 && snapshot->back().name == "封面.png");
        filter(lib, id, false, "  上海/照片_107.jpg  ");
        assert(lib.photos().size() == 1 && !lib.photos()[0].favorite);
        assert(lib.photos()[0].path == fs::canonical(path).u8string());
        lib.favorite(lib.photos()[0].path);
        waitFor(lib, "favorite", [&]{ return lib.photos().size() == 1 && lib.photos()[0].favorite; });
        filter(lib, 0, true, "");
        assert(lib.photos().size() == 1 && lib.photos()[0].name == "照片_107.JpG");
        const auto starred = lib.snapshot();
        lib.setAlbumName(id, "  初夏 · Ana's Trip  ");
        waitFor(lib, "custom album name", [&]{ return lib.folders()[0].name == "初夏 · Ana's Trip"; });
        assert(lib.snapshot() == starred && lib.folders()[0].folderName() == "旅行");
        assert(lib.folders()[0].path == fs::canonical(trip).u8string() && fs::exists(path));
        assert(lib.folders()[1].name == "旅行手记");
        filter(lib, 0, false, "Ana's trip");
        assert(lib.photos().size() == count+1);
        lib.setAlbumName(id, "初夏的上海");
        waitFor(lib, "rename while searching", [&]{ return lib.photos().empty(); });
        filter(lib, 0, true, "初夏");
        assert(lib.photos().size() == 1 && lib.photos()[0].path == starred->front().path);
    }
    fs::rename(trip, offline);
    {
        Library lib(profile);
        waitFor(lib, "offline startup", [&]{ return !lib.busy && !lib.folders().empty(); });
        assert(lib.folders().front().recursive && lib.folders().front().offline && lib.folders().front().name == "初夏的上海");
        assert(lib.photos().size() == count+2);
        filter(lib, id, true, {});
        assert(lib.photos().size() == 1 && lib.photos()[0].favorite);
        fs::rename(offline, trip);
        fs::remove(cover);
        write(path, "new");
        lib.refresh(id);
        waitFor(lib, "reattach", [&]{ return !lib.busy && !lib.folders()[0].offline; });
        assert(lib.folders()[0].name == "初夏的上海");
        assert(lib.photos().size() == 1 && lib.photos()[0].favorite && lib.photos()[0].bytes == 3);
        filter(lib, id, false, "");
        assert(lib.photos().size() == count);
        write(nested / "watch.bmp");
        waitFor(lib, "watcher", [&]{ return !lib.busy && lib.photos().size() == count+1; });
        lib.pause(true);
        lib.refresh(id);
        waitFor(lib, "paused refresh", [&]{ return lib.paused && lib.busy; });
        lib.setAlbumName(id, " \t ");
        waitFor(lib, "restore folder name", [&]{ return lib.folders()[0].name == "旅行"; });
        assert(lib.busy && lib.paused);
        lib.setAlbumName(id, "旧相册");
        lib.remove(id);
        waitFor(lib, "remove while paused", [&]{ return !lib.busy && lib.folders().size() == 1; });
        assert(fs::file_size(path) == 3);
    }
    {
        Library lib(profile);
        waitFor(lib, "reopen", [&]{ return lib.ready && !lib.busy; });
        assert(lib.folders().size() == 1 && lib.photos().size() == 1);
        assert(lib.photos()[0].name == "猫.webp");
        lib.add(trip.u8string());
        waitFor(lib, "re-add without old name", [&]{ return !lib.busy && lib.folders().size() == 2; });
        assert(lib.folders()[1].name == "旅行");
    }
    {
        // An album may contain the portable executable. Ignore its profile
        // even if a thumbnail directory is explicitly dropped on the UI.
        const auto root = fixture.base / "portable";
        const auto data = root / "SprigData";
        const auto cache = data / "thumbs-v2";
        fs::create_directories(cache);
        write(cache / "cached.jpg");
        write(root / "real.jpg");
        Library lib(data.u8string());
        lib.add(cache.u8string());
        waitFor(lib, "reject cache", [&]{ return !lib.message.empty(); });
        assert(lib.folders().empty());
        lib.add(root.u8string());
        waitFor(lib, "scan around profile", [&]{ return !lib.busy && !lib.folders().empty(); });
        assert(lib.photos().size() == 1 && lib.photos()[0].name == "real.jpg");
    }
    std::cout << "Library lifecycle passed\n";
}
