// SPDX-License-Identifier: MIT
#include "library.hpp"

#ifdef _WIN32
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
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
void renameFixture(const fs::path& from, const fs::path& to) {
    // Windows may briefly hold a handle on a directory just moved offline.
    const auto deadline = Clock::now()+2s;
    std::error_code ec;
    do {
        fs::rename(from, to, ec);
        if (!ec) return;
        if (ec != std::errc::permission_denied && ec != std::errc::device_or_resource_busy) break;
        std::this_thread::sleep_for(20ms);
    } while (Clock::now() < deadline);
    throw fs::filesystem_error("rename test directory", from, to, ec);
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
    const auto profile = (base/"scope-profile").u8string();
    const auto parent = base/fs::u8path("旅 行");
    const auto child = parent/fs::u8path("杭州");
    const auto mid = parent/fs::u8path("苏州");
    const auto deep = mid/fs::u8path("夜景");
    const auto star = deep/"night.jpg";
    fs::create_directories(child);
    fs::create_directories(deep);
    fs::create_directories(parent/"empty");
    fs::create_directories(parent/".hidden");
    write(parent/"cover.jpg");
    write(child/"a.jpg");
    write(star);
    write(parent/".hidden"/"ignored.png");
    write(parent/"empty"/"readme.txt");
    int root = 0, middle = 0, leaf = 0;
    {
        Library lib(profile);
        lib.addBatch({parent.u8string(),parent.u8string()});
        waitFor(lib, "tree", [&]{ return !lib.busy && lib.photos().size()==3; });
        assert(lib.folders().size()==4 && lib.sidebar().size()==1);
        assert(lib.folders()[3].depth==2 && lib.folders()[3].name=="夜景");
        const auto& nodes = lib.folders();
        root = nodes[0].id;
        middle = nodes[2].id;
        leaf = nodes[3].id;
        assert(nodes[0].total==3 && nodes[0].direct==1 && nodes[0].descendants==3);
        assert(nodes[1].name=="杭州" && nodes[1].parent==root);
        assert(nodes[2].name=="苏州" && nodes[2].parent==root && !nodes[2].aggregate());
        assert(nodes[3].parent==middle && nodes[3].source==root);
        filter(lib, root, false, "");
        assert(lib.photos().size()==1 && lib.photos()[0].name=="cover.jpg");
        assert(lib.cards().size()==2 && lib.cards().back().id==middle);
        assert(lib.cards().back().cover->path==fs::canonical(star).u8string());
        filter(lib,root,false,"night");
        assert(lib.photos().empty() && lib.cards().size()==1 && lib.cards()[0].count==1);
        assert(lib.children(root).size()==2 && lib.children(middle).front()==leaf);
        filter(lib, middle, false, "");
        assert(lib.photos().empty() && lib.cards().size()==1 && lib.cards()[0].id==leaf);
        lib.setScope(middle,true);
        waitFor(lib,"view subtree",[&]{return lib.photos().size()==1 && lib.cards().empty();});
        assert(lib.photos()[0].root==leaf);
        lib.reveal(leaf);
        waitFor(lib,"reveal ancestors",[&]{return lib.sidebar().size()==4;});
        lib.collapse(middle,true);
        waitFor(lib,"fold sub-branch",[&]{return lib.sidebar().size()==3;});
        lib.favorite(fs::canonical(star).u8string());
        lib.setAlbumName(leaf, "夜色");
        lib.setScope(middle, false);
        waitFor(lib, "explicit local scope", [&]{ return lib.photos().empty(); });
        filter(lib, root, false, "");
        lib.pause(true);
        lib.setScope(root, true);
        waitFor(lib, "summary without scanning", [&]{ return lib.paused && lib.photos().size()==3; });
        assert(!lib.busy && !lib.folder(middle)->aggregate());
        const auto summary = lib.snapshot();
        lib.setScope(root, true);
        lib.collapse(root, true);
        waitFor(lib, "fold", [&]{ return lib.sidebar().size()==1; });
        assert(lib.photos().size()==3 && lib.snapshot()==summary);
        lib.pause(false);
        lib.add(parent.u8string());
        waitFor(lib, "duplicate source", [&]{ return lib.added==root && !lib.message.empty(); });
        assert(lib.folders().size()==4);
    }
    {
        Library lib(profile);
        waitFor(lib, "tree restart", [&]{ return lib.ready && !lib.busy; });
        assert(lib.sidebar().size()==1 && lib.folder(leaf)->name=="夜色");
        assert(lib.folder(root)->aggregate() && !lib.folder(middle)->aggregate());
        filter(lib, root, false, "夜色");
        assert(lib.photos().size()==1 && lib.isFavorite(lib.photos()[0].path));
        lib.setAlbumName(middle, "姑苏");
        filter(lib, root, false, "姑苏");
        assert(lib.photos().size()==1 && lib.photos()[0].root==leaf);
        lib.collapse(root, false);
        waitFor(lib, "expand", [&]{ return lib.sidebar().size()==3; });
        lib.exclude(middle, true);
        waitFor(lib, "exclude", [&]{ return lib.exclusions().size()==1 && lib.photos().empty(); });
        assert(lib.folders().size()==2 && lib.folder(root)->total==2);
        const auto hidden = fs::canonical(star).u8string();
        lib.favorite(hidden);
        assert(!lib.isFavorite(hidden));
        waitFor(lib, "reject toggle in hidden branch", [&]{ return !lib.message.empty(); });
        assert(lib.isFavorite(hidden));
        filter(lib, 0, true, "");
        assert(lib.photos().empty());
        filter(lib, 0, false, "");
        assert(lib.photos().size()==2);
        fs::create_directories(parent/"later");
        write(parent/"later"/"later.png");
        write(deep/"hidden.bmp");
        waitFor(lib, "discover new subfolder automatically", [&]{ return !lib.busy && lib.photos().size()==3; });
        assert(lib.folders().size()==3 && !lib.folder(leaf));
        lib.refresh();
        filter(lib, root, false, "");
        assert(lib.photos().size()==3);
    }
    {
        Library lib(profile);
        waitFor(lib, "exclusion restart", [&]{ return lib.ready && !lib.busy; });
        assert(lib.folders().size()==3 && lib.exclusions().size()==1 && lib.photos().size()==3);
        lib.exclude(middle, false);
        waitFor(lib, "restore", [&]{ return !lib.busy && lib.photos().size()==5; });
        assert(lib.folder(leaf)->name=="夜色" && lib.folder(root)->descendants==4);
        filter(lib, root, true, "");
        assert(lib.photos().size()==1 && lib.photos()[0].name=="night.jpg");
        fs::remove(parent/"later"/"later.png");
        lib.refresh(leaf);
        waitFor(lib, "prune empty nodes", [&]{ return !lib.busy && lib.folders().size()==4; });
        lib.exclude(leaf, true);
        waitFor(lib, "last child hidden", [&]{ return lib.exclusions().size()==1; });
        assert(!lib.folder(middle) && lib.folder(root)->descendants==1 && lib.folder(root)->nodes==4);
        assert(lib.folder(root)->indexed==4 && lib.folder(root)->total==2);
        lib.exclude(leaf, false);
        waitFor(lib, "show empty intermediate again", [&]{ return !lib.busy && lib.folders().size()==4; });
        assert(lib.folder(middle)->name=="姑苏" && lib.inBranch(leaf,root) && !lib.inBranch(root,middle));
        lib.exclude(middle, true);
        lib.remove(root);
        waitFor(lib, "remove whole tree", [&]{ return lib.folders().empty(); });
        assert(lib.photos().empty() && lib.exclusions().empty() && fs::exists(star));
        assert(!lib.isFavorite(fs::canonical(star).u8string()));
    }
    {
        Library lib(profile);
        waitFor(lib, "removed tree restart", [&]{ return lib.ready && !lib.busy; });
        assert(lib.folders().empty() && lib.exclusions().empty() && lib.photos().empty());
        lib.add(parent.u8string());
        waitFor(lib,"readmit tree",[&]{return !lib.busy && lib.photos().size()==4;});
        root=lib.folders().front().id;
        auto first=lib.children(root).front();
        auto branch=lib.children(root).back();
        int last=lib.children(branch).front();
        lib.exclude(last,true);
        waitFor(lib,"deeper rule",[&]{return !lib.folder(last);});
        lib.exclude(branch,true);
        waitFor(lib,"hidden parent rule",[&]{return lib.exclusions().size()==2;});
        filter(lib, root, false, "missing");
        lib.excludeChildren(root);
        waitFor(lib,"all children even during search",[&]{return lib.exclusions().size()==3;});
        assert(!lib.folder(first) && lib.children(root).empty());
        fs::create_directories(parent/"C");
        write(parent/"C"/"new.jpg");
        lib.refresh(root);
        waitFor(lib,"new sibling",[&]{return !lib.busy && lib.children(root).size()==1;});
        filter(lib,0,false,"");
        assert(lib.photos().size()==2);
        lib.restoreAll(root);
        waitFor(lib,"restore all",[&]{return !lib.busy && lib.photos().size()==5;});
        assert(lib.exclusions().empty() && lib.folder(last) && lib.children(root).size()==3);
    }
}

void sharedAlbums(const fs::path& base) {
    const auto profile = (base/"shared-profile").u8string();
    const auto trip = base/fs::u8path("江南");
    const auto city = trip/fs::u8path("杭州");
    const auto lake = city/fs::u8path("西湖");
    const auto bridge = lake/fs::u8path("断桥");
    const auto sibling = trip/fs::u8path("杭州湾");
    fs::create_directories(bridge);
    fs::create_directories(sibling);
    write(trip/"trip.jpg");
    write(city/"city.jpg");
    write(bridge/"bridge.jpg");
    write(sibling/"bay.jpg");
    const auto star=fs::canonical(bridge/"bridge.jpg").u8string();
    const auto path=fs::canonical(city).u8string();
    int root=0, child=0, independent=0, nested=0;
    {
        Library lib(profile);
        lib.add(trip.u8string());
        waitFor(lib,"first tree",[&]{return !lib.busy && lib.photos().size()==4;});
        root=lib.folders().front().id;
        child=lib.folders()[1].id;
        nested=lib.folders()[3].id;
        assert(lib.folder(nested)->name=="断桥" && lib.folder(nested)->depth==3);
        lib.setAlbumName(nested,"长桥");
        waitFor(lib,"rename relative child",[&]{return lib.folder(nested)->name=="长桥";});
        lib.setAlbumName(nested,"");
        waitFor(lib,"restore relative name",[&]{return lib.folder(nested)->name=="断桥";});
        assert(!lib.topLevel(path));
        lib.favorite(star);
        lib.setAlbumName(child,"我的杭州");
        lib.setScope(child,true);
        lib.add(path);
        waitFor(lib,"independent child",[&]{return !lib.busy && lib.topLevel(path);});
        independent=lib.topLevel(path);
        assert(lib.topLevel(fs::u8path(path).generic_u8string()+"/")==independent);
        assert(independent!=child && lib.folder(independent)->name=="杭州");
        assert(lib.folder(independent)->total==2 && !lib.folder(independent)->aggregate());
        assert(lib.folder(child)->aggregate() && lib.folder(child)->name=="我的杭州");
        assert(lib.photos().size()==4 && !lib.inBranch(independent,root));
        assert(lib.folders().back().name=="断桥");
        filter(lib,independent,false,"");
        assert(lib.photos().size()==1 && lib.photos()[0].root==independent);
        filter(lib,child,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].root==nested);
        filter(lib,0,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].path==star);
        filter(lib,0,false,"断桥");
        assert(lib.photos().size()==1);
        lib.setAlbumName(independent,"周末");
        lib.collapse(root,true);
        filter(lib,0,false,"周末");
        assert(lib.photos().size()==2 && lib.sidebar().size()==2);
        lib.add(path);
        waitFor(lib,"duplicate top-level",[&]{return lib.added==independent;});
        assert(lib.folders().size()==8);
    }
    {
        Library lib(profile);
        waitFor(lib,"overlap restart",[&]{return lib.ready && !lib.busy;});
        assert(lib.folder(root)->collapsed && lib.folder(independent)->name=="周末");
        assert(!lib.folder(independent)->aggregate() && lib.folder(child)->aggregate());
        lib.setScope(independent,true);
        filter(lib,independent,true,"");
        assert(lib.photos().size()==1 && lib.isFavorite(lib.photos()[0].path));
        auto independentRows=lib.snapshot();
        lib.exclude(child,true);
        waitFor(lib,"private exclusion",[&]{return !lib.folder(child);});
        assert(lib.photos().size()==1 && lib.photos()[0].path==star && lib.snapshot()==independentRows);
        filter(lib,0,false,"");
        assert(lib.photos().size()==4 && lib.folder(root)->total==2);
        // Open tabs keep their own search, order and scope. Rebuilding them
        // must neither publish a different grid nor leak excluded members.
        auto before=lib.snapshot();
        auto revision=lib.revision;
        auto gallery=[&](Library::View view){
            Library::PhotoList result;
            bool finished=false;
            lib.refreshGallery(std::move(view),[&](Library::PhotoList rows){
                result=std::move(rows);
                finished=true;
            });
            waitFor(lib,"refresh tab",[&]{return finished;});
            assert(lib.snapshot()==before && lib.revision==revision);
            return result;
        };
        assert(!gallery({child,false,true,"",{}}));
        const auto list=gallery({root,false,true,"",{sprig::SortKey::Name,true}});
        assert(list && list->size()==2 && list->front().name=="bay.jpg");
        auto all=gallery({0,true,false,"bridge",{}});
        assert(all && all->size()==1 && all->front().path==star);
        auto local=gallery({independent,false,false,"bridge",{}});
        assert(local && local->empty());
        auto own=gallery({independent,false,true,"bridge",{}});
        assert(own && own->size()==1 && own->front().path==star);
        lib.favorite(star);
        lib.exclude(child,false);
        filter(lib,child,true,"");
        assert(lib.photos().empty());
        lib.favorite(star);
        lib.remove(root);
        waitFor(lib,"preserve independent root",[&]{return !lib.busy && lib.folders().size()==3;});
        assert(lib.folder(independent)->name=="周末" && lib.exclusions().empty());
        assert(lib.isFavorite(star));
        filter(lib,0,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].path==star);
        // Import a parent after its child, then remove the old source before
        // the new scanner has a chance to run.
        lib.pause(true);
        lib.add(trip.u8string());
        lib.remove(independent);
        waitFor(lib,"overlapping parent while paused",[&]{return lib.paused && lib.roots().size()==1 && lib.folders().front().id!=independent;});
        assert(lib.photos().size()==1 && lib.photos()[0].path==star);
        filter(lib,0,false,"");
        lib.pause(false);
        waitFor(lib,"parent scan",[&]{return !lib.busy && lib.photos().size()==4;});
    }
    {
        Library lib(profile);
        waitFor(lib,"parent restart",[&]{return lib.ready && !lib.busy;});
        const auto parent=lib.folders().front().id;
        lib.pause(true);
        lib.add(path);
        lib.remove(parent);
        filter(lib,0,true,"");
        assert(lib.paused && lib.photos().size()==1 && lib.photos()[0].path==star);
        assert(lib.folders().size()==3 && lib.folder(lib.topLevel(path))->total==2);
        lib.pause(false);
        lib.add(trip.u8string());
        waitFor(lib,"parent tree last",[&]{return !lib.busy && lib.folders().size()==8;});
        lib.remove(lib.topLevel(path));
        waitFor(lib,"remove independent",[&]{return lib.folders().size()==5;});
        assert(lib.photos().size()==1 && lib.isFavorite(lib.photos()[0].path) && fs::exists(bridge/"bridge.jpg"));
        lib.pause(true);
        lib.add(path);
        waitFor(lib,"local overlap",[&]{return lib.paused && lib.topLevel(path);});
        const auto local=lib.topLevel(path);
        assert(lib.folder(local)->direct==1);
        lib.setScope(local,true);
        lib.remove(lib.folders().front().id);
        filter(lib,0,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].path==star && lib.folder(local)->total==2);
        lib.setScope(local,false);
        filter(lib,local,false,"");
        assert(lib.photos().size()==1 && lib.cards().size()==1);
    }
    {
        Library lib(profile);
        waitFor(lib,"local view restart",[&]{return lib.ready && !lib.busy;});
        assert(lib.photos().size()==2 && lib.folders()[0].indexed==2 && !lib.folders()[0].aggregate());
        lib.setScope(lib.folders()[0].id,true);
        filter(lib,0,true,"");
        assert(lib.photos().size()==1 && lib.photos()[0].path==star);
    }
}

// A file may be new to one source and already the visible cover of another.
void sharedCovers(const fs::path& base) {
    const auto root=base/"covers", album=root/"album", leaf=album/"leaf";
    fs::create_directories(leaf);
    const auto old=leaf/"old.jpg", recent=leaf/"new.jpg";
    const auto stamp=fs::file_time_type::clock::now();
    write(old,"old");
    fs::last_write_time(old,stamp-24h);
    Library lib((base/"covers-data").u8string());
    lib.addBatch({root.u8string(),album.u8string()});
    waitFor(lib,"two sources",[&]{return !lib.busy && lib.roots().size()==2;});
    const int first=lib.topLevel(root.u8string()), second=lib.topLevel(album.u8string());
    filter(lib,second,false,"");
    auto cover=[&]{return lib.cards().front().cover;};
    assert(cover()->bytes==3);
    write(recent,"newest");
    fs::last_write_time(recent,stamp);
    lib.refresh(second);
    waitFor(lib,"new cover",[&]{return !lib.busy && cover()->bytes==6;});
    // The parent sees this revision first. Its scan must also invalidate the
    // former cover in the independent source, even before its next scan.
    fs::last_write_time(recent,stamp-48h);
    lib.refresh(first);
    waitFor(lib,"second membership",[&]{return !lib.busy && lib.folder(first)->total==2;});
    assert(cover()->bytes==3 && lib.cards().front().count==2);
    fs::remove(old);
    lib.refresh(second);
    waitFor(lib,"removed cover",[&]{return !lib.busy && lib.cards().front().count==1;});
    assert(cover()->bytes==6);
}

void existingCollections(const fs::path& base) {
    const auto root=base/"existing", data=base/"existing-data";
    const auto leaf=root/"A-B"/"C", other=root/"A-B"/"D";
    fs::create_directories(leaf);
    fs::create_directories(other);
    write(root/"root.jpg");
    write(leaf/"star.png");
    write(other/"next.jpg");
    const auto starred=fs::canonical(leaf/"star.png").u8string();
    int id,child;
    {
        Library lib(data.u8string());
        lib.add(root.u8string());
        waitFor(lib,"create current collection",[&]{return !lib.busy && lib.photos().size()==3;});
        id=lib.folders().front().id;
        child=lib.folders()[1].id;
        lib.favorite(starred);
        waitFor(lib,"star persisted",[&]{return lib.isFavorite(starred);});
    }
    auto update=[&](const char* sql) {
        sqlite3* db=nullptr;
        assert(sqlite3_open((data/"library.sqlite").u8string().c_str(),&db)==SQLITE_OK);
        assert(sqlite3_exec(db,sql,nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(sqlite3_close(db)==SQLITE_OK);
    };
    update("PRAGMA user_version=0; UPDATE albums SET scope=-1;"
           "UPDATE albums SET name='A-B-C' WHERE name='C';"
           "UPDATE albums SET name='label-with-hyphens' WHERE name='D';");
    {
        Library lib(data.u8string());
        waitFor(lib,"preserve automatic scope",[&]{return lib.ready && !lib.busy;});
        assert(!lib.folder(id)->aggregate() && lib.folder(child)->aggregate());
        auto sub=lib.children(child);
        assert(sub.size()==2 && lib.folder(sub[0])->name=="C");
        assert(lib.folder(sub[1])->name=="label-with-hyphens");
        filter(lib,id,false,"label-with-hyphens");
        assert(lib.photos().empty() && lib.cards().size()==1 && lib.cards()[0].count==1);
        assert(fs::u8path(lib.cards()[0].cover->path).filename()=="next.jpg");
    }
    // Use the same on-disk relationships as a merged 0.9.4 source.
    update("UPDATE album_photos SET album=(SELECT id FROM albums WHERE parent IS NULL);"
           "DELETE FROM albums WHERE parent IS NOT NULL; UPDATE albums SET mode=0;");
    const auto away=base/"unmounted";
    renameFixture(root,away);
    {
        Library lib(data.u8string());
        waitFor(lib,"keep offline source",[&]{return lib.ready && !lib.busy;});
        assert(lib.folder(id)->offline && lib.folders().size()==1 && lib.photos().size()==3);
        renameFixture(away,root);
        // Span a full conversion batch and validate the count on both sides.
        for(int i=0;i<520;++i) write(other/(std::to_string(i)+".jpg"));
        lib.refresh(id);
        waitFor(lib,"relink on successful scan",[&]{return !lib.busy && lib.folders().size()==4;});
        filter(lib,id,false,"");
        assert(lib.folder(id)->aggregate() && lib.photos().size()==523 && lib.isFavorite(starred));
        lib.setScope(id,false);
        waitFor(lib,"relinked view",[&]{return lib.photos().size()==1 && lib.cards().size()==1;});
        assert(lib.cards().front().count==522);
        for(int i=0;i<520;++i) fs::remove(other/(std::to_string(i)+".jpg"));
        lib.refresh(id);
        waitFor(lib,"prune temporary conversion fixtures",[&]{
            return !lib.busy && lib.folder(id)->total==3 && lib.cards().front().count==2;
        });
    }
    update("UPDATE album_photos SET album=(SELECT id FROM albums WHERE parent IS NULL),hidden=1 "
           "WHERE album IN (SELECT id FROM albums WHERE parent IS NOT NULL);"
           "DELETE FROM albums WHERE parent IS NOT NULL; UPDATE albums SET mode=1;");
    {
        Library lib(data.u8string());
        waitFor(lib,"keep local-only collection",[&]{return lib.ready && !lib.busy;});
        assert(lib.photos().size()==1 && lib.folder(id)->hidden==2 && lib.children(id).empty());
        lib.setScope(id,true);
        waitFor(lib,"explicit recursive opt-in",[&]{return !lib.busy && lib.photos().size()==3;});
        assert(lib.folder(id)->aggregate() && lib.isFavorite(starred) && lib.folder(id)->hidden==0);
        filter(lib,id,true,"");
        assert(lib.photos().size()==1 && lib.photos().front().path==starred);
    }
}

void favoriteUpdates(const fs::path& base) {
    const auto root = base/"updates";
    fs::create_directories(root/"nested");
    write(root/"nested"/"image.jpg");
    const auto path = fs::canonical(root/"nested"/"image.jpg").u8string();
    std::atomic<int> replies{0};
    Library lib((base/"updates-profile").u8string(), [&]{ ++replies; });
    lib.add(root.u8string());
    waitFor(lib, "new album", [&]{ return !lib.busy && lib.photos().size()==1; });
    const int id = lib.folders().front().id;
    lib.setScope(id,true);
    waitFor(lib,"aggregate while paused",[&]{return lib.folder(id)->aggregate();});
    const auto original = lib.snapshot();
    const auto revision = lib.revision;
    lib.favorite(path);
    assert(lib.isFavorite(path));
    lib.favorite(path);
    assert(!lib.isFavorite(path));
    lib.pause(true);
    waitFor(lib, "rapid toggles", [&]{ return lib.paused; });
    assert(!lib.isFavorite(path) && lib.snapshot()==original && lib.revision==revision);
    filter(lib, id, false, "");
    const auto album = lib.snapshot();
    filter(lib, 0, false, "");
    assert(lib.snapshot()==original);
    filter(lib, id, false, "");
    assert(lib.snapshot()==album);
    filter(lib, id, false, "", {sprig::SortKey::Name, true});
    assert(lib.snapshot()!=album);
    filter(lib, id, false, "");
    assert(lib.snapshot()==album);

    // Deliver rejection, restoration and success in one poll, in that order.
    const int child=lib.children(id).front();
    lib.exclude(child,true);
    waitFor(lib, "hide while paused", [&]{ return lib.photos().empty(); });
    const int before = replies;
    lib.favorite(path);
    lib.exclude(child,false);
    lib.favorite(path);
    const auto deadline = Clock::now()+10s;
    while (replies < before+3 && Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    assert(replies >= before+3 && lib.poll() && !lib.message.empty());
    assert(lib.photos().size()==1 && lib.isFavorite(original->front().path));
    assert(lib.snapshot()!=album);
    filter(lib, 0, true, "");
    assert(lib.photos().size()==1);
    lib.favorite(path);
    waitFor(lib, "leave favorites", [&]{ return lib.photos().empty(); });
    assert(!lib.isFavorite(path));
    filter(lib, id, false, "");
    const auto beforeChange = lib.snapshot();
    filter(lib, 0, false, "");
    write(root/"nested"/"image.jpg", "changed");
    lib.pause(false);
    waitFor(lib, "new file stamp", [&]{ return !lib.busy && lib.photos().size()==1 && lib.photos().front().bytes==7; });
    filter(lib, id, false, "");
    assert(lib.snapshot()!=beforeChange && lib.photos().size()==1);
    assert(lib.photos().front().bytes==7 && beforeChange->front().bytes==0);
    lib.favorite(path);
    lib.remove(id);
    waitFor(lib, "remove after toggle", [&]{ return lib.folders().empty(); });
    assert(!lib.isFavorite(path) && lib.photos().empty());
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
    lib.add(root.u8string());
    waitFor(lib, "paused tree", [&]{ return lib.paused && lib.busy && lib.folders().size()==1; });
    lib.pause(false);
    waitFor(lib, "bulk import", [&]{ return !lib.busy && !lib.paused; });
    assert(lib.folders().size()==2*albums+1 && lib.photos().size()==albums*8);
    assert(lib.folders()[5].name=="2" && lib.folders().back().name=="same");
    lib.collapse(lib.folders().front().id,false);
    waitFor(lib,"first level",[&]{return lib.sidebar().size()==albums+1;});
    const auto first = lib.folders().front().id;
    const auto last = lib.folders().back().id;
    filter(lib, last, false, {});
    assert(lib.photos().size()==8);
    for (const auto& photo : lib.photos()) assert(photo.root==last);
    lib.add(root.u8string());
    waitFor(lib, "bulk reimport", [&]{ return !lib.busy && !lib.message.empty(); });
    assert(lib.folders().size()==2*albums+1 && lib.photos().size()==8);
    lib.remove(first);
    waitFor(lib, "bulk removal", [&]{ return !lib.busy && lib.folders().empty() && lib.photos().empty(); });
}
}

int main() try {
    Fixture fixture;
    subfolders(fixture.base);
    sharedAlbums(fixture.base);
    sharedCovers(fixture.base);
    existingCollections(fixture.base);
    favoriteUpdates(fixture.base);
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
        lib.setScope(id,true);
        lib.add(nested.u8string());
        waitFor(lib, "nested overlap", [&]{ return !lib.busy && lib.roots().size()==2; });
        assert(lib.photos().size()==count+1);
        lib.remove(lib.topLevel(fs::canonical(nested).u8string()));
        waitFor(lib, "drop nested", [&]{ return lib.roots().size()==1; });
        lib.add(other.u8string());
        waitFor(lib, "second root", [&]{ return !lib.busy && lib.photos().size() == count+2; });
        assert(lib.roots().size() == 2);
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
        assert(lib.photos().size() == 1 && !lib.isFavorite(lib.photos()[0].path));
        assert(lib.photos()[0].path == fs::canonical(path).u8string());
        const auto single = lib.snapshot();
        lib.favorite(single->front().path);
        waitFor(lib, "favorite", [&]{ return lib.isFavorite(single->front().path); });
        assert(lib.snapshot() == single);
        filter(lib, 0, true, "");
        assert(lib.photos().size() == 1 && lib.photos()[0].name == "照片_107.JpG");
        const auto starred = lib.snapshot();
        lib.setAlbumName(id, "  初夏 · Ana's Trip  ");
        waitFor(lib, "custom album name", [&]{ return lib.folders()[0].name == "初夏 · Ana's Trip"; });
        assert(lib.snapshot() == starred && lib.folders()[0].folderName() == "旅行");
        assert(lib.folders()[0].path == fs::canonical(trip).u8string() && fs::exists(path));
        assert(lib.folders()[lib.roots()[1]].name == "旅行手记");
        filter(lib, 0, false, "Ana's trip");
        assert(lib.photos().size() == count+1);
        lib.setAlbumName(id, "初夏的上海");
        waitFor(lib, "rename while searching", [&]{ return lib.photos().empty(); });
        filter(lib, 0, true, "初夏");
        assert(lib.photos().size() == 1 && lib.photos()[0].path == starred->front().path);
    }
    renameFixture(trip, offline);
    {
        Library lib(profile);
        waitFor(lib, "offline startup", [&]{ return !lib.busy && !lib.folders().empty(); });
        assert(lib.folders().front().aggregate() && lib.folders().front().offline && lib.folders().front().name == "初夏的上海");
        assert(lib.photos().size() == count+2);
        filter(lib, id, true, {});
        assert(lib.photos().size() == 1 && lib.isFavorite(lib.photos()[0].path));
        renameFixture(offline, trip);
        fs::remove(cover);
        write(path, "new");
        lib.refresh(id);
        waitFor(lib, "reattach", [&]{ return !lib.busy && !lib.folders()[0].offline; });
        assert(lib.folders()[0].name == "初夏的上海");
        assert(lib.photos().size() == 1 && lib.isFavorite(lib.photos()[0].path) && lib.photos()[0].bytes == 3);
        filter(lib, id, false, "");
        assert(lib.photos().size() == count);
        write(nested / "watch.bmp");
        waitFor(lib, "watcher", [&]{ return !lib.busy && lib.photos().size() == count+1; });
        const auto watched = fs::canonical(nested / "watch.bmp").u8string();
        lib.favorite(watched);
        filter(lib, id, true, "watch.bmp");
        assert(lib.photos().size()==1 && lib.isFavorite(watched));
        fs::remove(nested / "watch.bmp");
        lib.refresh(id);
        waitFor(lib, "favorite removed by rescan", [&]{ return !lib.busy && lib.photos().empty(); });
        assert(!lib.isFavorite(watched));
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
        waitFor(lib, "re-add without old name", [&]{ return !lib.busy && lib.roots().size() == 2; });
        assert(lib.folders()[lib.roots()[1]].name == "旅行");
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
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
