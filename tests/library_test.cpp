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
void filter(Library& lib, int id, bool favorites, const std::string& query, sprig::Order order = {},
            sprig::FolderScope scope = {}) {
    auto previous = lib.revision;
    lib.filter(id, favorites, query, order, std::move(scope));
    waitFor(lib, "filter", [&]{ return lib.revision > previous; });
}
}

int main() {
    Fixture fixture;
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
        lib.add(trip.u8string());
        waitFor(lib, "same album twice", [&]{ return lib.added == id && !lib.message.empty(); });
        assert(lib.folders().size() == 1);
        filter(lib,id,false,"",{},{"",true});
        assert(lib.photos().size()==1 && lib.photos().front().name=="封面.png");
        assert(lib.directories().at("").total==count+1 && lib.directories().at("").direct==1);
        assert(lib.directories().at("华东").total==count && lib.directories().at("华东").direct==0);
        assert(lib.directories().at("华东").children.at(0)=="华东/上海");
        filter(lib,id,false,"",{},{"华东",true});
        assert(lib.photos().empty() && lib.directories().at("").total==count+1);
        filter(lib,id,false,"",{},{"华东",false});
        assert(lib.photos().size()==count);
        filter(lib,id,false,"107",{},{"华东/上海",true});
        assert(lib.photos().size()==1 && lib.directories().at("华东").total==1);
        filter(lib,0,false,"");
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
        assert(lib.folders().front().offline && lib.folders().front().name == "初夏的上海");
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
    {
        // The order of adding or removing nested albums must not determine
        // who keeps the favorite or whether an image is returned twice.
        const auto dir=fixture.base/"A", b=dir/"B", c=b/"C";
        fs::create_directories(c);
        fs::create_directories(dir/"BB");
        fs::create_directories(dir/"B_100%");
        write(dir/"root.jpg"); write(b/"b.jpg"); write(c/"deep.jpg");
        write(dir/"BB"/"bb.jpg"); write(dir/"B_100%"/"literal.jpg");
        const auto data=(fixture.base/"nested-data").u8string();
        int aId,bId,cId;
        {
            Library lib(data);
            auto add=[&](const fs::path& path){
                const auto size=lib.folders().size();
                lib.add(path.u8string());
                waitFor(lib,"add album",[&]{return !lib.busy && lib.folders().size()==size+1;});
                return lib.folders().back().id;
            };
            bId=add(b);
            filter(lib,bId,false,"deep");
            lib.favorite(lib.photos().at(0).path);
            waitFor(lib,"favorite in subtree",[&]{return lib.photos().front().favorite;});
            filter(lib,0,false,"");
            aId=add(dir);
            cId=add(c);
            assert(lib.photos().size()==5);
            filter(lib,aId,false,"",{},{"B",false});
            assert(lib.photos().size()==2 && lib.directories().at("").children.size()==3);
            assert(lib.directories().at("B").direct==1 && lib.directories().at("B").total==2);
            const auto beforeTree=lib.revision;
            lib.showTree(aId,true);
            lib.showTree(bId,true);
            waitFor(lib,"two album trees",[&]{return lib.tree(aId) && lib.tree(bId);});
            assert(lib.revision==beforeTree && lib.tree(aId).get()==&lib.directories());
            assert(lib.tree(bId)->at("").total==2 && lib.tree(bId)->at("C").direct==1);
            filter(lib,aId,false,"",{},{"B_100%",false});
            assert(lib.photos().size()==1 && lib.photos().front().name=="literal.jpg");
            filter(lib,aId,false,"",{},{"B",true});
            assert(lib.photos().size()==1 && lib.photos().front().name=="b.jpg");
            filter(lib,cId,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().name=="deep.jpg");
            // Searches and independent nested roots must not truncate either tree.
            const auto previous=lib.tree(aId);
            filter(lib,bId,false,"deep");
            assert(lib.directories().at("").total==1 && lib.tree(bId)->at("").total==2);
            for (auto name : {"part10","part2"}) {
                fs::create_directory(c/name);
                write(c/name/"new.jpg");
            }
            lib.refresh(cId);
            waitFor(lib,"refresh nested trees",[&]{
                return !lib.busy && lib.tree(aId)->at("").total==7 && lib.tree(bId)->at("").total==4;
            });
            assert(previous->at("").total==5 && lib.photos().size()==1);
            assert(lib.tree(aId)->at("B/C").children.front()=="B/C/part2");
            assert(lib.tree(bId)->at("C").children.back()=="C/part10");
            lib.showTree(bId,false);
            fs::remove(c/"part2"/"new.jpg");
            fs::remove(c/"part10"/"new.jpg");
            lib.refresh(cId);
            waitFor(lib,"collapse and prune",[&]{
                return !lib.busy && !lib.tree(bId) && lib.tree(aId)->at("B/C").children.empty();
            });
            lib.setAlbumName(bId,"中层相册");
            filter(lib,0,false,"中层相册");
            assert(lib.photos().size()==2);
        }
        {
            Library lib(data);
            waitFor(lib,"nested reopen",[&]{return !lib.busy && lib.folders().size()==3;});
            assert(lib.photos().size()==5);
            filter(lib,bId,false,"");
            assert(lib.photos().size()==2);
            lib.pause(true);
            lib.showTree(cId,true);
            waitFor(lib,"tree while paused",[&]{return lib.paused && lib.tree(cId);});
            lib.remove(cId);
            waitFor(lib,"remove leaf while paused",[&]{return lib.paused && lib.folders().size()==2;});
            assert(!lib.tree(cId));
            filter(lib,bId,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().root==bId);
            lib.remove(aId);
            lib.pause(false);
            waitFor(lib,"remove outer album",[&]{return !lib.busy && lib.folders().size()==1;});
            filter(lib,0,false,"");
            assert(lib.photos().size()==2);
            filter(lib,0,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().name=="deep.jpg");
            assert(fs::exists(dir/"root.jpg") && fs::exists(c/"deep.jpg"));
        }
    }
    {
        const auto data=(fixture.base/"excluded-data").u8string();
        const auto album=fixture.base/"album", sub=album/fs::u8path("华东");
        const auto first=sub/"part2", second=sub/"part20", deep=first/"deep";
        fs::create_directories(deep);
        fs::create_directories(second);
        write(album/"root.jpg");
        write(sub/"local.jpg");
        write(first/"first.jpg");
        write(deep/"star.jpg");
        write(second/"second.jpg");
        const auto star=fs::canonical(deep/"star.jpg").u8string();
        int root, nested;
        {
            Library lib(data);
            lib.add(album.u8string());
            waitFor(lib,"exclusion fixture",[&]{return !lib.busy && lib.photos().size()==5;});
            root=lib.folders().front().id;
            assert(!lib.folders().front().hasChildren);
            lib.trackBranches(true);
            waitFor(lib,"unopened album disclosure",[&]{return lib.folders().front().hasChildren;});
            assert(!lib.tree(root));
            lib.showTree(root,true);
            lib.favorite(star);
            filter(lib,0,true,"");
            assert(lib.photos().size()==1 && lib.tree(root)->at("").total==5);

            // A hides B. Without a separate B album, even B/C's favorite
            // is hidden in the aggregate views.
            lib.exclude(root,"华东");
            filter(lib,0,true,"");
            assert(lib.photos().empty() && lib.isExcluded(star));
            assert(lib.tree(root)->at("").total==1 && !lib.tree(root)->count("华东"));
            assert(!lib.folders().front().hasChildren);
            filter(lib,0,false,"star.jpg");
            assert(lib.photos().empty());
            filter(lib,0,false,"");
            assert(lib.photos().size()==1 && lib.photos().front().name=="root.jpg");

            // Adding B makes B and C independently visible, without
            // changing A's existing exclusion or its open tree.
            lib.add(sub.u8string());
            waitFor(lib,"overlapping album",[&]{return !lib.busy && lib.folders().size()==2;});
            nested=lib.folders().back().id;
            assert(lib.photos().size()==5 && !lib.isExcluded(star));
            assert(!lib.folders().front().hasChildren && lib.folders().back().hasChildren && !lib.tree(nested));
            assert(lib.isExcluded(star,root) && !lib.isExcluded(star,nested));
            lib.showTree(nested,true);
            filter(lib,nested,false,"");
            assert(lib.photos().size()==4 && lib.directories().at("part2/deep").total==1);
            assert(lib.tree(nested)->at("").total==4 && lib.tree(root)->at("").children.empty());
            filter(lib,root,false,"");
            assert(lib.photos().size()==1 && !lib.directories().count("华东"));
            filter(lib,root,false,"star.jpg");
            assert(lib.photos().empty());
            filter(lib,0,true,"star.jpg");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);

            // A custom name matches only photos visible in that album.
            // Matching both names must still return each path once.
            lib.setAlbumName(root,"春季选集");
            lib.setAlbumName(nested,"秋季选集");
            filter(lib,0,false,"春季选集");
            assert(lib.photos().size()==1 && lib.photos().front().name=="root.jpg");
            filter(lib,0,true,"春季选集");
            assert(lib.photos().empty());
            filter(lib,0,false,"秋季选集");
            assert(lib.photos().size()==4);
            filter(lib,0,false,"选集");
            assert(lib.photos().size()==5);
        }
        {
            Library lib(data);
            lib.trackBranches(true);
            waitFor(lib,"reopen independent album",[&]{
                return !lib.busy && lib.folders().size()==2 && lib.folders().back().hasChildren;
            });
            assert(!lib.folders().front().hasChildren && !lib.tree(nested));
            assert(lib.photos().size()==5 && lib.excluded(root).at(0)=="华东");
            filter(lib,nested,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
            filter(lib,0,false,"");
            lib.remove(nested);
            waitFor(lib,"remove only visible album for subtree",[&]{return !lib.busy && lib.folders().size()==1;});
            assert(lib.photos().size()==1 && lib.isExcluded(star) && lib.excluded(root).at(0)=="华东");
            lib.add(sub.u8string());
            waitFor(lib,"re-add independent album",[&]{return !lib.busy && lib.folders().size()==2;});
            nested=lib.folders().back().id;
            lib.showTree(root,true);
            lib.showTree(nested,true);
            lib.setAlbumName(nested,"秋季选集");
            lib.restore(root,"");
            filter(lib,0,false,"选集");
            assert(lib.photos().size()==5 && lib.tree(root)->at("").total==5 && lib.folders().front().hasChildren);
            filter(lib,0,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
            const auto before=lib.exclusionRevision;
            lib.exclude(root,"华东/part2");
            waitFor(lib,"exclude from outer tree only",[&]{return lib.exclusionRevision>before;});
            assert(lib.photos().size()==1 && lib.excluded(root).size()==1 && lib.excluded(nested).empty());
            assert(lib.isExcluded(star,root) && lib.isExcluded(fs::canonical(first).u8string(),root));
            assert(!lib.isExcluded(fs::canonical(second).u8string(),root));
            assert(!lib.tree(root)->count("华东/part2") && lib.tree(nested)->at("").total==4);
            filter(lib,0,false,"star");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
            filter(lib,root,false,"",{},{"华东",true});
            assert(lib.photos().size()==1 && lib.directories().at("华东").children.size()==1);
            assert(lib.directories().at("华东").children.front()=="华东/part20");
            write(deep/"later.png");
            lib.refresh();
        }
        {
            Library lib(data);
            waitFor(lib,"remember exclusion after scan",[&]{return !lib.busy && lib.folders().size()==2;});
            assert(lib.excluded(root).at(0)=="华东/part2" && lib.photos().size()==6);
            const auto later=fs::canonical(deep/"later.png").u8string();
            assert(lib.isExcluded(later,root) && !lib.isExcluded(later,nested) && fs::exists(deep/"star.jpg"));
            filter(lib,root,false,"");
            assert(lib.photos().size()==3);
            lib.restore(root,"华东/part2");
            filter(lib,nested,true,"");
            assert(lib.excluded(root).empty() && lib.photos().size()==1 && lib.photos().front().path==star);
            // The search matches only one sibling. The action must still
            // enumerate every immediate, indexed sibling, including itself.
            filter(lib,root,false,"second",{},{"华东",true});
            assert(lib.directories().at("华东").children.size()==1);
            lib.exclude(root,"华东/part20",true);
            lib.filter(nested,false,"star");
            filter(lib,root,false,"");
            assert(lib.photos().size()==2 && lib.excluded(root).size()==2);
            assert(lib.excluded(root).front()=="华东/part2" && lib.excluded(root).back()=="华东/part20");
            filter(lib,nested,false,"");
            assert(lib.photos().size()==5 && lib.directories().at("").children.size()==2);
            filter(lib,0,false,"");
            assert(lib.photos().size()==6);
            lib.restore(root,"华东/part2");
            filter(lib,root,false,"");
            assert(lib.photos().size()==5 && lib.excluded(root).size()==1 && !lib.isExcluded(star,root));
            lib.restore(root,"");
            filter(lib,0,false,"");
            assert(lib.photos().size()==6 && lib.excluded(root).empty());
            // Only a path hidden in every containing album disappears
            // globally. The scanner's owner may hide it while A shows it.
            lib.exclude(nested,"part2/deep");
            lib.exclude(root,"华东/part2");
            filter(lib,0,false,"");
            assert(lib.photos().size()==4 && lib.isExcluded(star));
            filter(lib,0,true,"");
            assert(lib.photos().empty());
            lib.restore(root,"");
            filter(lib,0,false,"");
            assert(lib.photos().size()==6 && !lib.isExcluded(star) && lib.isExcluded(star,nested));
            filter(lib,nested,false,"");
            assert(lib.photos().size()==3 && !lib.directories().count("part2/deep"));
            filter(lib,0,false,"秋季选集");
            assert(lib.photos().size()==3);
            filter(lib,0,true,"春季选集");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
            filter(lib,0,true,"star");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
            filter(lib,0,false,"");
            lib.remove(nested);
            waitFor(lib,"remove exclusion owner",[&]{return !lib.busy && lib.folders().size()==1;});
            assert(lib.excluded(nested).empty() && !lib.isExcluded(star) && lib.photos().size()==6);
            filter(lib,0,true,"");
            assert(lib.photos().size()==1 && lib.photos().front().path==star);
        }
    }
    std::cout << "Library lifecycle passed\n";
}
