// SPDX-License-Identifier: MIT
#include "library.hpp"
#include "scan.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

namespace sprig {
namespace {
using namespace indexing;
using namespace std::chrono_literals;

void check(sqlite3* db, int result) {
    if (result != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

struct Statement {
    sqlite3* db;
    sqlite3_stmt* stmt = nullptr;
    Statement(sqlite3* db, const char* sql) : db(db) {
        check(db, sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr));
    }
    Statement(const Statement&) = delete;
    ~Statement() { sqlite3_finalize(stmt); }
    void bind(int col, std::int64_t n) {
        check(db, sqlite3_bind_int64(stmt, col, n));
    }
    void bind(int col, const std::string& value) {
        check(db, sqlite3_bind_text(stmt, col, value.data(), int(value.size()), SQLITE_TRANSIENT));
    }
    template<class... Args>
    int run(const Args&... args) {
        int col = 1;
        (bind(col++, args), ...);
        next();
        return sqlite3_changes(db);
    }
    bool next() {
        const int result = sqlite3_step(stmt);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) check(db, result);
        check(db, sqlite3_reset(stmt));
        return false;
    }
    std::string text(int col) const {
        const auto* s = sqlite3_column_text(stmt, col);
        return s ? reinterpret_cast<const char*>(s) : "";
    }
    std::int64_t number(int col) const { return sqlite3_column_int64(stmt, col); }
};

// Compare runs of digits by value, even when the number is too long for an
// integer. Keep a deterministic order for equal names from different folders.
template<class Item>
bool nameLess(const Item& a, const Item& b) {
    std::string_view x = a.name, y = b.name;
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : int(c); };
    auto number = [&](std::string_view& s) {
        while (!s.empty() && s.front() == '0') s.remove_prefix(1);
        std::size_t n = 0;
        while (n < s.size() && digit(s[n])) ++n;
        auto significant = s.substr(0, n);
        s.remove_prefix(n);
        return significant;
    };
    while (!x.empty() && !y.empty()) {
        if (digit(x.front()) && digit(y.front())) {
            auto m = number(x), n = number(y);
            if (m.size() != n.size()) return m.size() < n.size();
            if (m != n) return m < n;
        } else {
            int m = lower(x.front()), n = lower(y.front());
            if (m != n) return m < n;
            x.remove_prefix(1);
            y.remove_prefix(1);
        }
    }
    if (x.empty() != y.empty()) return x.empty();
    if (a.name != b.name) return a.name < b.name;
    return a.path < b.path;
}

void trim(std::string& value) {
    constexpr auto spaces = " \r\n\t";
    value.erase(0, value.find_first_not_of(spaces));
    value.erase(value.find_last_not_of(spaces) + 1);
}

enum class Op { Add, Inspect, Scope, Collapse, Exclude, SetAlbumName, Remove, Refresh, Pause, Favorite, Filter };
struct Request {
    Op op;
    std::string value;
    int id = 0;
    bool flag = false;
    std::uint64_t serial = 0;
    Order order;
    Subfolders mode = Subfolders::Include;
    std::vector<std::string> paths;
};
} // namespace

std::string Folder::folderName() const {
    auto leaf = fs::u8path(path).filename().u8string();
    return leaf.empty() ? path : leaf;
}

struct Library::Worker {
    fs::path profile;
    std::function<void()> wake;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Request> requests;
    std::atomic<std::uint64_t> requestedFilter{0};
    bool stop = false;
    struct Snapshot {
        std::shared_ptr<const Photos> rows;
        std::shared_ptr<const Tree> tree;
        std::unique_ptr<Favorites> favorites;
        std::vector<bool> applyToggle; // One reply per click, in request order.
        std::vector<int> forgotten;
        std::deque<std::vector<std::string>> choices;
        std::string notice;
        std::uint64_t serial = 0;
        int added = 0, scanned = 0;
        bool busy = false, paused = false, discovering = false;
    };
    std::unique_ptr<Snapshot> pending;

    // Only touched from the index thread.
    sqlite3* db = nullptr;
    std::map<int, Folder> folders;
    std::vector<int> forgotten;
    std::shared_ptr<const Tree> tree;
    using PathIndex = std::map<fs::path, int, PathLess>;
    PathIndex roots;
    std::unordered_map<int, PathIndex> directories; // private to each top-level album
    std::deque<int> queued;
    std::deque<Discovery> discoveries;
    std::unordered_map<int, Watch> watches;
    std::optional<Scan> scan;
    Clock::time_point lastProgress, lastResults;
    int completedPhotos = 0;
    std::shared_ptr<const Photos> visible;
    struct Gallery {
        int album;
        Order order;
        std::weak_ptr<const Photos> rows;
    };
    std::vector<Gallery> galleries;
    std::unique_ptr<Favorites> refreshedFavorites;
    Request filter{Op::Filter, {}};
    bool paused = false, dirty = true, treeDirty = true;
    std::thread thread;

    Worker(const std::string& path, std::function<void()> signal)
        : profile(fs::u8path(path)), wake(std::move(signal)), thread([this]{ run(); }) {}
    ~Worker() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        cv.notify_one();
        thread.join();
    }
    bool post(Request cmd) {
        {
            std::lock_guard lock(mutex);
            if (stop) return false;
            if (cmd.op == Op::Filter) {
                cmd.serial = ++requestedFilter;
                if (!requests.empty() && requests.back().op == Op::Filter) requests.pop_back();
            }
            requests.push_back(std::move(cmd));
        }
        cv.notify_one();
        return true;
    }
    void publish(std::string notice = {}, int added = 0, std::vector<std::string> choices = {},
                 std::optional<bool> favoriteResult = {}) {
        if (treeDirty) rebuildTree();
        {
            std::lock_guard lock(mutex);
            if (!pending) pending = std::make_unique<Snapshot>();
            pending->rows = visible;
            pending->serial = filter.serial;
            pending->tree = tree;
            if (refreshedFavorites) {
                // A rescan or removal already accounts for all earlier toggles.
                pending->favorites = std::move(refreshedFavorites);
                std::fill(pending->applyToggle.begin(), pending->applyToggle.end(), false);
            }
            if (favoriteResult.has_value()) pending->applyToggle.push_back(*favoriteResult);
            pending->forgotten.insert(pending->forgotten.end(), forgotten.begin(), forgotten.end());
            forgotten.clear();
            pending->busy = scan || !queued.empty() || !discoveries.empty();
            pending->paused = paused;
            pending->discovering = !discoveries.empty();
            pending->scanned = pending->discovering ? discoveries.front().checked
                : completedPhotos + (scan ? scan->scanned : 0);
            if (!notice.empty()) pending->notice = std::move(notice);
            if (added) pending->added = added;
            if (!choices.empty()) pending->choices.push_back(std::move(choices));
        }
        if (wake) wake();
    }
    void exec(const char* sql) {
        check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
    }
    void open() {
        fs::create_directories(profile);
        profile = fs::canonical(profile);
        const auto filename = (profile / "library.sqlite").u8string();
        const int rc = sqlite3_open(filename.c_str(), &db);
        check(db, rc);
        sqlite3_busy_timeout(db, 3000);
        // The same directory can have an independent entry in each source.
        // Photo identity (including favorites) is shared across all sources.
        exec(R"sql(
            PRAGMA foreign_keys=ON;
            PRAGMA temp_store=MEMORY;
            PRAGMA journal_mode=WAL;
            PRAGMA synchronous=NORMAL;
            CREATE TABLE IF NOT EXISTS albums(
                id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT NOT NULL, name TEXT NOT NULL,
                source INTEGER REFERENCES albums(id) ON DELETE CASCADE, parent INTEGER REFERENCES albums(id),
                mode INTEGER NOT NULL DEFAULT 0, scope INTEGER NOT NULL DEFAULT -1,
                collapsed INTEGER NOT NULL DEFAULT 0, excluded INTEGER NOT NULL DEFAULT 0,
                UNIQUE(source,path)
            );
            CREATE UNIQUE INDEX IF NOT EXISTS top_level ON albums(path) WHERE source IS NULL;
            CREATE INDEX IF NOT EXISTS by_parent ON albums(parent);
            CREATE TABLE IF NOT EXISTS photos(
                id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, modified INTEGER NOT NULL,
                bytes INTEGER NOT NULL, day TEXT NOT NULL, favorite INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS by_modified ON photos(modified DESC,path);
            CREATE INDEX IF NOT EXISTS starred ON photos(id) WHERE favorite=1;
            CREATE TABLE IF NOT EXISTS album_photos(
                album INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE,
                photo INTEGER NOT NULL REFERENCES photos(id) ON DELETE CASCADE,
                hidden INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(album,photo)
            ) WITHOUT ROWID;
            CREATE INDEX IF NOT EXISTS by_photo ON album_photos(photo);
            CREATE TRIGGER IF NOT EXISTS forget_photo AFTER DELETE ON album_photos
                WHEN NOT EXISTS(SELECT 1 FROM album_photos WHERE photo=OLD.photo)
                BEGIN DELETE FROM photos WHERE id=OLD.photo; END;
            CREATE TEMP VIEW suppressed AS WITH RECURSIVE hidden(id) AS (
                SELECT id FROM albums WHERE excluded=1
                UNION SELECT a.id FROM albums a JOIN hidden h ON a.parent=h.id
            ) SELECT id FROM hidden;
            CREATE TEMP VIEW visible_members AS SELECT album,photo FROM album_photos
                WHERE hidden=0 AND album NOT IN (SELECT id FROM suppressed);
        )sql");
        Statement list(db, "SELECT id,path,name,mode,parent,scope,collapsed,excluded,"
                           "(SELECT COUNT(*) FROM album_photos WHERE album=id AND hidden=0),"
                           "(SELECT COUNT(*) FROM album_photos WHERE album=id AND hidden=1) FROM albums ORDER BY id");
        while (list.next()) {
            auto& f = registerFolder(int(list.number(0)),
                makeFolder(list.text(1), Subfolders(list.number(3)), int(list.number(4))));
            f.name = list.text(2);
            f.scope = int(list.number(5));
            f.collapsed = list.number(6) != 0;
            f.excluded = list.number(7) != 0;
            f.direct = int(list.number(8));
            f.hidden = int(list.number(9));
        }
        readFavorites();
        reload();
        publish();
    }
    // Include hidden photos. Only losing the final membership forgets a star.
    void readFavorites() {
        auto paths = std::make_unique<Favorites>();
        Statement q(db, "SELECT path FROM photos WHERE favorite=1");
        while (q.next()) paths->insert(q.text(0));
        refreshedFavorites = std::move(paths);
    }
    void invalidateGalleries(bool refresh = true) {
        galleries.clear();
        if (refresh) dirty = true;
    }
    void reload() {
        if (!dirty || filter.serial != requestedFilter) return;
        const auto order = filter.order;
        const bool gallery = !filter.flag && filter.value.empty();
        // A tab can keep a previous album alive. Reuse its exact ordering
        // until the index changes, without keeping any closed tabs in memory.
        if (gallery) {
            galleries.erase(std::remove_if(galleries.begin(), galleries.end(),
                [](const Gallery& g){ return g.rows.expired(); }), galleries.end());
            for (const auto& g : galleries) {
                if (g.album != filter.id || g.order.key != order.key || g.order.ascending != order.ascending) continue;
                if (auto rows = g.rows.lock()) {
                    visible = std::move(rows);
                    dirty = false;
                    return;
                }
            }
        }
        const auto active = folders.find(filter.id);
        const bool subtree = active != folders.end() && active->second.mode == Subfolders::Tree && active->second.aggregate();
        std::string sql;
        if (subtree) sql = branch;
        sql += "SELECT path,day,modified,bytes,";
        sql += filter.id ? "album" : "MIN(album)";
        sql += " FROM photos p JOIN visible_members m ON m.photo=p.id WHERE 1 ";
        if (filter.id) sql += subtree ? "AND album IN (SELECT id FROM branch) " : "AND album=?1 ";
        if (filter.flag) sql += "AND favorite=1 ";
        if (!filter.value.empty())
            sql += "AND (instr(day,?2)>0 OR instr(lower(replace(path,'\\','/')),lower(?2))>0 "
                "OR album IN (WITH RECURSIVE named(id) AS ("
                "SELECT id FROM albums WHERE instr(lower(replace(name,'\\','/')),lower(?2))>0 "
                "UNION SELECT a.id FROM albums a JOIN named ON a.parent=named.id) SELECT id FROM named)) ";
        // Both keys identify the same photo. Let SQLite group via the smaller
        // starred index in Favorites, or by membership in All Photos.
        if (!filter.id) sql += filter.flag ? "GROUP BY p.id " : "GROUP BY m.photo ";
        if (order.key == SortKey::Modified)
            sql += order.ascending ? "ORDER BY modified ASC,path DESC" : "ORDER BY modified DESC,path";
        Statement q(db, sql.c_str());
        if (filter.id) q.bind(1, filter.id);
        if (!filter.value.empty()) q.bind(2, filter.value);
        auto rows = std::make_shared<Photos>();
        if (gallery) {
            if (active != folders.end()) rows->reserve(subtree ? active->second.total : active->second.direct);
            else if (visible) rows->reserve(visible->size());
        }
        while (q.next()) {
            if (filter.serial != requestedFilter) return;
            auto path = q.text(0);
            auto name = path.substr(path.find_last_of("/\\") + 1);
            rows->push_back({std::move(path), std::move(name), q.text(1), q.number(2),
                std::uint64_t(q.number(3)), int(q.number(4))});
        }
        if (order.key == SortKey::Name) {
            std::sort(rows->begin(), rows->end(), nameLess<Photo>);
            if (!order.ascending) std::reverse(rows->begin(), rows->end());
        }
        if (filter.serial != requestedFilter) return;
        visible = std::move(rows);
        if (gallery) galleries.push_back({filter.id, order, visible});
        dirty = false;
    }
    void schedule(int id) {
        if (std::find(queued.begin(), queued.end(), id) == queued.end()) queued.push_back(id);
    }
    // Scopes follow physical parent links. Folding only changes sidebar rows.
    static constexpr auto branch =
        "WITH RECURSIVE branch(id) AS (SELECT ?1 UNION ALL SELECT a.id FROM albums a JOIN branch b ON a.parent=b.id) ";

    Folder makeFolder(std::string path, Subfolders mode, int parent) const {
        Folder f;
        f.path = std::move(path);
        f.mode = mode;
        f.parent = parent;
        f.defaultName = f.folderName();
        if (parent) {
            const auto& p = folders.at(parent);
            f.source = p.source;
            if (p.parent) f.defaultName = p.defaultName + "-" + f.defaultName;
        }
        return f;
    }
    Folder& registerFolder(int id, Folder f) {
        f.id = id;
        auto path = fs::u8path(f.path);
        if (!f.parent) {
            f.source = id;
            roots.emplace(path, id);
            queued.push_back(id);
        }
        directories[f.source].emplace(std::move(path), id);
        treeDirty = true;
        return folders.emplace(id, std::move(f)).first->second;
    }
    void rebuildTree() {
        auto result = std::make_shared<Tree>();
        std::unordered_map<int, std::vector<int>> children;
        // Parents always precede their children in insertion order. Aggregate
        // counts from the leaves upwards without asking SQLite once per node.
        for (auto& pair : folders) {
            auto& f = pair.second;
            f.total = f.direct;
            f.indexed = f.direct + f.hidden;
            f.nodes = 1;
            f.descendants = 0;
            f.offline = folders.at(f.source).offline;
            children[f.parent].push_back(f.id);
        }
        for (auto it = folders.rbegin(); it != folders.rend(); ++it) {
            auto& f = it->second;
            if (f.parent) {
                auto& parent = folders.at(f.parent);
                parent.indexed += f.indexed;
                parent.nodes += f.nodes;
                if (f.excluded || !f.total) continue;
                parent.total += f.total;
                parent.descendants += f.descendants+1;
            }
        }
        // Keep the user's root order and sort siblings by folder name.
        std::vector<int> stack;
        auto push = [&](int id) {
            auto it = children.find(id);
            if (it == children.end()) return;
            auto& list = it->second;
            if (id) std::sort(list.begin(), list.end(), [&](int a, int b) {
                return nameLess(folders.at(a), folders.at(b));
            });
            stack.insert(stack.end(), list.rbegin(), list.rend());
        };
        push(0);
        while (!stack.empty()) {
            const auto& f = folders.at(stack.back());
            stack.pop_back();
            if (f.excluded) {
                result->exclusions.push_back(f);
                continue;
            }
            if (f.parent && !f.total) {
                // Its last nonempty child was excluded. Keep the parent in
                // the index for restoration without leaving an empty row.
                push(f.id);
                continue;
            }
            // One indentation level, even for very deep physical paths.
            if (!f.parent || (f.direct && !folders.at(f.source).collapsed))
                result->sidebar.push_back(result->albums.size());
            result->index.emplace(f.id, result->albums.size());
            result->albums.push_back(f);
            push(f.id);
        }
        tree = std::move(result);
        treeDirty = false;
    }
    template<class Value>
    void updateAlbum(const char* sql, int id, const Value& value) {
        Statement(db, sql).run(value, id);
        treeDirty = true;
    }
    void setAlbumName(int id, const std::string& name) {
        auto& f = folders.at(id);
        const auto& display = name.empty() ? f.defaultName : name;
        if (f.name == display) return;
        updateAlbum("UPDATE albums SET name=? WHERE id=?", id, display);
        f.name = display;
        if (!filter.value.empty()) dirty = true;
    }
    int insertAlbum(std::string path, Subfolders mode, int parent = 0) {
        auto f = makeFolder(std::move(path), mode, parent);
        f.name = f.defaultName;
        Statement q(db, "INSERT INTO albums(path,name,mode,source,parent) VALUES(?,?,?,NULLIF(?,0),NULLIF(?,0))");
        q.run(f.path, f.name, int(mode), f.source, parent);
        const int id = int(sqlite3_last_insert_rowid(db));
        registerFolder(id, std::move(f));
        return id;
    }
    // Called only when a photo is found. Retain intermediate folders, but
    // never create rows for empty branches or unrelated files.
    int ensureNode(int source, fs::path dir) {
        const auto& albumIds = directories.at(source);
        std::vector<fs::path> missing;
        while (!albumIds.count(dir)) {
            missing.push_back(dir);
            if (!dir.has_relative_path()) throw std::runtime_error("Missing album root");
            dir = dir.parent_path();
        }
        int id = albumIds.at(dir);
        for (auto it = missing.rbegin(); it != missing.rend(); ++it)
            id = insertAlbum(it->u8string(), Subfolders::Tree, id);
        return id;
    }
    void stopScan(int id) {
        if (scan && scan->id == id) scan.reset();
        watches.erase(id);
    }
    void setScope(Folder& f, bool include) {
        const int id = f.id;
        if (f.mode == Subfolders::Tree) {
            // An explicit choice must still replace the automatic (-1) default.
            if (f.scope == int(include)) return;
            updateAlbum("UPDATE albums SET scope=? WHERE id=?", id, include);
            if (f.aggregate() != include) invalidateGalleries(filter.id == id);
            f.scope = include;
            return;
        }
        if (include == f.aggregate()) return;
        stopScan(id);
        exec("BEGIN IMMEDIATE");
        const auto mode = include ? Subfolders::Include : Subfolders::Ignore;
        updateAlbum("UPDATE albums SET mode=? WHERE id=?", id, int(mode));
        f.mode = mode;
        if (include) {
            linkExisting(id);
            f.hidden = 0;
        } else {
            // Keep out-of-scope memberships to retain stars on disconnected drives.
            auto prefix = f.path;
            const std::string sep(1, char(fs::path::preferred_separator));
            if (prefix.back() != sep.front()) prefix += sep;
            Statement hide(db, "UPDATE album_photos SET hidden=1 WHERE album=? AND photo IN "
                               "(SELECT p.id FROM photos p JOIN album_photos m ON m.photo=p.id "
                               "WHERE m.album=?1 AND instr(substr(p.path,length(?2)+1),?3)>0)");
            f.hidden = hide.run(id, prefix, sep);
            f.direct -= f.hidden;
        }
        exec("COMMIT");
        invalidateGalleries();
        schedule(id);
    }
    void collapse(int id, bool value) {
        auto& f = folders.at(id);
        if (f.parent || f.mode != Subfolders::Tree || f.collapsed == value) return;
        updateAlbum("UPDATE albums SET collapsed=? WHERE id=?", id, value);
        f.collapsed = value;
    }
    void exclude(Folder& f, bool value) {
        if (!f.parent || f.excluded == value) return;
        updateAlbum("UPDATE albums SET excluded=? WHERE id=?", f.id, value);
        f.excluded = value;
        if (value && filter.id && folders.at(filter.id).source == f.source &&
            contains(fs::u8path(f.path), fs::u8path(folders.at(filter.id).path)))
            filter.id = f.source;
        // Interrupt an in-flight walk before it can enter an excluded folder.
        if (!value || (scan && scan->id == f.source)) {
            stopScan(f.source);
            schedule(f.source);
        }
        invalidateGalleries();
    }
    void remove(int id) {
        if (folders.at(id).parent) return;
        stopScan(id);
        queued.erase(std::remove(queued.begin(), queued.end(), id), queued.end());
        // A cascade drops only links from this source, including its exclusions.
        Statement(db, "DELETE FROM albums WHERE id=?").run(id);
        readFavorites();
        roots.erase(fs::u8path(folders.at(id).path));
        for (const auto& [path, album] : directories.at(id)) {
            if (filter.id == album) filter.id = 0;
            forgotten.push_back(album);
            folders.erase(album);
        }
        directories.erase(id);
        treeDirty = true;
        invalidateGalleries();
    }
    fs::path checkedRoot(const std::string& path) {
        Error ec;
        auto root = fs::canonical(fs::u8path(path), ec);
        if (ec || !fs::is_directory(root, ec)) {
            publish("文件夹不可访问，请检查权限或连接。");
            return {};
        }
        if (contains(profile, root)) {
            publish("不能将枝头的数据目录添加到相册。");
            return {};
        }
        return root;
    }
    // Link already indexed photos in the same transaction as the new source.
    // This also protects stars if the user removes the original while paused.
    void linkExisting(int id) {
        auto& root = folders.at(id);
        const char sep = char(fs::path::preferred_separator);
        auto prefix = root.path;
        if (prefix.back() != sep) prefix += sep;
        auto end = prefix;
        ++end.back(); // indexed binary range, including the separator
        Statement files(db, "SELECT id,path FROM photos WHERE path>=? AND path<? ORDER BY path");
        files.bind(1, prefix);
        files.bind(2, end);
        Statement link(db, "INSERT INTO album_photos(album,photo) VALUES(?,?) "
                           "ON CONFLICT(album,photo) DO UPDATE SET hidden=0 WHERE hidden=1");
        const auto dotDir = std::string(1,sep)+".";
        std::string previousDir;
        int owner = id;
        bool linked = false;
        while (files.next()) {
            auto file = files.text(1);
            const auto last = file.rfind(sep);
            if (last >= prefix.size()) {
                if (root.mode == Subfolders::Ignore || file.find(dotDir,prefix.size()-1)!=std::string::npos)
                    continue;
                if (root.mode == Subfolders::Tree && file.compare(0,last,previousDir)!=0) {
                    previousDir = file.substr(0,last);
                    owner = ensureNode(id,fs::u8path(previousDir));
                }
            } else owner = id;
            if (link.run(owner, files.number(0))) {
                ++folders.at(owner).direct;
                linked = true;
            }
        }
        if (linked) invalidateGalleries();
    }
    void add(const std::string& path, Subfolders mode) {
        auto root = checkedRoot(path);
        if (root.empty()) return;
        if (auto it = roots.find(root); it != roots.end())
            return publish("已添加为顶层相册 · " + folders.at(it->second).name, it->second);
        exec("BEGIN IMMEDIATE");
        const int id = insertAlbum(root.u8string(), mode);
        linkExisting(id);
        exec("COMMIT");
        reload();
        publish({}, id);
    }
    void startDiscovery(const std::vector<std::string>& paths) {
        Discovery d;
        std::set<fs::path, PathLess> seen;
        for (auto i = paths.rbegin(); i != paths.rend(); ++i) {
            auto dir = checkedRoot(*i);
            if (!dir.empty() && seen.insert(dir).second) d.dirs.push_back(std::move(dir));
        }
        if (!d.dirs.empty()) discoveries.push_back(std::move(d));
        publish();
    }
    void discover() {
        auto& d = discoveries.front();
        const auto start = Clock::now();
        for (int n = 0; n < 1024 && Clock::now()-start < 30ms; ++n) {
            Error ec;
            if (d.current == fs::directory_iterator{}) {
                if (d.dirs.empty()) {
                    auto choices = std::move(d.found);
                    const bool incomplete = d.incomplete;
                    discoveries.pop_front();
                    return publish(incomplete ? "部分文件夹无法读取，已跳过。" : "", 0, std::move(choices));
                }
                d.dir = std::move(d.dirs.back());
                d.dirs.pop_back();
                ++d.checked;
                if (auto it = roots.find(d.dir); it != roots.end()) {
                    publish("已添加为顶层相册 · " + folders.at(it->second).name, it->second);
                    continue;
                }
                d.current = fs::directory_iterator(d.dir, ec);
                if (ec) { d.incomplete = true; continue; }
            }
            if (d.current != fs::directory_iterator{}) {
                if (!fs::is_regular_file(d.current->symlink_status(ec))) {
                    FileStamp stamp{};
                    const auto kind = classify(d.current->path(), stamp);
                    if (kind == Kind::Directory && !contains(profile, d.current->path())) {
                        d.found.push_back(d.dir.u8string());
                        d.current = {};
                        continue;
                    }
                    if (kind == Kind::Failed) d.incomplete = true;
                }
                d.current.increment(ec);
                if (ec) d.incomplete = true;
            }
            if (d.current == fs::directory_iterator{} && !ec) add(d.dir.u8string(), Subfolders::Tree);
        }
        if (Clock::now()-d.progress > 150ms) {
            d.progress = Clock::now();
            publish();
        }
    }
    void handle(Request cmd) {
        // A filesystem refresh may have pruned the selected node while the
        // UI was posting a command. Never apply it to a different album.
        if (cmd.id && !folders.count(cmd.id)) {
            if (cmd.op != Op::Filter) return publish();
            cmd.id = 0;
        }
        switch (cmd.op) {
        case Op::Add:
            for (const auto& path : cmd.paths) add(path, cmd.mode);
            return;
        case Op::Inspect:
            return startDiscovery(cmd.paths);
        case Op::Scope:
            setScope(folders.at(cmd.id), cmd.flag);
            break;
        case Op::Collapse:
            collapse(cmd.id, cmd.flag);
            break;
        case Op::Exclude:
            exclude(folders.at(cmd.id), cmd.flag);
            break;
        case Op::SetAlbumName:
            setAlbumName(cmd.id, cmd.value);
            break;
        case Op::Remove:
            remove(cmd.id);
            break;
        case Op::Refresh:
            if (cmd.id) schedule(folders.at(cmd.id).source);
            else for (const auto& root : roots) schedule(root.second);
            break;
        case Op::Pause:
            paused = cmd.flag;
            break;
        case Op::Favorite: {
            Statement q(db, "UPDATE photos SET favorite=1-favorite WHERE path=? AND "
                            "EXISTS(SELECT 1 FROM visible_members WHERE photo=photos.id)");
            const bool changed = q.run(cmd.value) != 0;
            if (changed && filter.flag) {
                dirty = true;
                reload();
            }
            return publish(changed ? "" : "请先将图片所在的文件夹添加到相册。", 0, {}, changed);
        }
        case Op::Filter:
            filter = std::move(cmd);
            dirty = true;
            break;
        }
        reload();
        publish();
    }
    bool viewing(int source) const {
        return !filter.id || folders.at(filter.id).source == source;
    }
    void begin() {
        auto& s = scan.emplace(folders.at(queued.front()));
        queued.pop_front();
        watches.erase(s.id);
        watches[s.id].start(s.root, profile, s.mode != Subfolders::Ignore);
        Statement q(db, "SELECT path,modified,bytes,album FROM visible_members m JOIN photos p ON p.id=m.photo "
                        "WHERE album=?1 OR album IN (SELECT id FROM albums WHERE source=?1)");
        q.bind(1, s.id);
        while (q.next()) s.previous.emplace(q.text(0), FileStamp{q.number(1), q.number(2), int(q.number(3))});
    }
    // Throttle across root boundaries as well as within a large folder. A
    // batch of small albums should not rebuild the entire grid for each one.
    void scanProgress(bool force, bool incomplete = false) {
        const auto now = Clock::now();
        const bool results = dirty && (force || now - lastResults >= 350ms);
        if (results) {
            reload();
            lastResults = Clock::now();
        }
        if (force || results || now - lastProgress >= 150ms) {
            publish(incomplete ? "部分目录无法读取，已保留上次索引。" : "");
            lastProgress = Clock::now();
        }
    }
    void finish() {
        auto& s = *scan;
        Error ec;
        const bool online = fs::is_directory(s.root, ec);
        auto& source = folders.at(s.id);
        if (source.offline == online) {
            source.offline = !online;
            treeDirty = true;
        }
        // A failed or interrupted walk cannot prove any files have disappeared.
        if (online && !s.incomplete && !s.previous.empty()) {
            exec("BEGIN IMMEDIATE");
            Statement del(db, "DELETE FROM album_photos WHERE album=? AND photo=(SELECT id FROM photos WHERE path=?)");
            for (const auto& old : s.previous) {
                auto& owner = folders.at(old.second.owner);
                owner.direct -= del.run(owner.id, old.first);
            }
            if (s.mode == Subfolders::Tree) {
                // Prune empty branches bottom up. Keep excluded nodes and
                // their ancestors so restoring an exclusion remains possible.
                std::set<int> retained;
                std::vector<int> empty;
                for (auto it = folders.rbegin(); it != folders.rend(); ++it) {
                    const auto& f = it->second;
                    if (f.source != s.id || !f.parent) continue;
                    if (f.direct || f.excluded || retained.count(f.id)) retained.insert(f.parent);
                    else empty.push_back(f.id);
                }
                Statement prune(db, "DELETE FROM albums WHERE id=?");
                for (int id : empty) {
                    if (filter.id == id) filter.id = s.id;
                    prune.run(id);
                    forgotten.push_back(id);
                    directories.at(s.id).erase(fs::u8path(folders.at(id).path));
                    folders.erase(id);
                }
            }
            exec("COMMIT");
            readFavorites();
            treeDirty = true;
            invalidateGalleries(viewing(s.id));
        }
        const bool incomplete = s.incomplete && online;
        const bool force = queued.empty() || incomplete || (filter.id && viewing(s.id));
        completedPhotos += s.scanned;
        scan.reset();
        if (queued.empty()) completedPhotos = 0;
        scanProgress(force, incomplete);
    }
    void tick() {
        if (!scan) begin();
        auto& s = *scan;
        const auto& nodes = directories.at(s.id);
        const auto changes = s.next(profile, watches.at(s.id), [&](const fs::path& path) {
            const auto it = nodes.find(path);
            return it != nodes.end() && folders.at(it->second).excluded;
        });
        if (!changes.empty()) {
            exec("BEGIN IMMEDIATE");
            Statement upsert(db, "INSERT INTO photos(path,modified,bytes,day) VALUES(?,?,?,?) "
                "ON CONFLICT(path) DO UPDATE SET modified=excluded.modified,bytes=excluded.bytes,day=excluded.day");
            Statement link(db, "INSERT OR IGNORE INTO album_photos(album,photo) SELECT ?,id FROM photos WHERE path=?");
            std::string_view previousDir;
            int currentOwner = s.id;
            for (const auto& [path, stamp] : changes) {
                upsert.run(path, stamp.ms, stamp.bytes, localDay(stamp.ms));
                if (stamp.owner) continue;
                if (s.mode == Subfolders::Tree) {
                    // Consecutive files from one directory share their album.
                    const std::string_view file = path;
                    const auto dir = file.substr(0, file.rfind(char(fs::path::preferred_separator))+1);
                    if (dir != previousDir) {
                        currentOwner = ensureNode(s.id, fs::u8path(path).parent_path());
                        previousDir = dir;
                    }
                }
                folders.at(currentOwner).direct += link.run(currentOwner, path);
                treeDirty = true;
            }
            exec("COMMIT");
            invalidateGalleries(); // A shared photo may also be visible in another album.
        }
        if (s.finished()) return finish();
        scanProgress(false);
    }
    void monitor() {
        for (const auto& [path, id] : roots) {
            const bool offline = folders.at(id).offline;
            Error ec;
            if (fs::is_directory(path, ec) == offline || (!offline && watches[id].changed()))
                schedule(id);
        }
    }
    void run() {
        try {
            open();
            for (;;) {
                std::deque<Request> batch;
                bool quit, timedOut = false;
                {
                    std::unique_lock lock(mutex);
                    if (paused || (!scan && queued.empty() && discoveries.empty())) {
                        auto changed = [&]{ return stop || !requests.empty(); };
                        if (paused || folders.empty()) cv.wait(lock, changed);
                        else timedOut = !cv.wait_for(lock, 1200ms, changed);
                    }
                    batch.swap(requests);
                    quit = stop;
                }
                for (auto& cmd : batch) handle(std::move(cmd));
                if (quit) break;
                if (timedOut) monitor();
                if (!paused && !discoveries.empty()) discover();
                else if (!paused && (scan || !queued.empty())) tick();
            }
        } catch (const std::exception& error) {
            {
                std::lock_guard lock(mutex);
                stop = true;
                requests.clear();
            }
            scan.reset();
            queued.clear();
            discoveries.clear();
            // A failed transaction may have modified the working tree. Keep
            // the last complete snapshot until the database is opened again.
            if (!tree) tree = std::make_shared<Tree>();
            treeDirty = false;
            forgotten.clear();
            publish(std::string("索引无法读写，请检查权限与磁盘空间并重启。") + error.what());
        }
        if (db) sqlite3_close(db);
    }
};

Library::Library(const std::string& profile, std::function<void()> wake)
    : worker_(std::make_unique<Worker>(profile, std::move(wake))) {}
Library::~Library() = default;

bool Library::poll() {
    std::unique_ptr<Worker::Snapshot> update;
    bool stopped;
    {
        std::lock_guard lock(worker_->mutex);
        update.swap(worker_->pending);
        stopped = worker_->stop;
    }
    if (!update) return false;
    ready = true;
    if (update->rows && update->serial == worker_->requestedFilter &&
        (visible_ != update->rows || appliedFilter_ != update->serial)) {
        appliedFilter_ = update->serial;
        visible_ = std::move(update->rows);
        ++revision;
    }
    tree_ = std::move(update->tree);
    // Acknowledgements arrive in request order even if several wakeups merged.
    if (update->favorites) favorites_ = std::move(*update->favorites);
    for (bool apply : update->applyToggle) {
        if (apply) {
            auto& path = pendingFavorites_.front();
            if (!favorites_.erase(path)) favorites_.insert(std::move(path));
        }
        pendingFavorites_.pop_front();
    }
    if (stopped) pendingFavorites_.clear();
    forgotten = std::move(update->forgotten);
    for (auto& batch : update->choices) choices.push_back(std::move(batch));
    message = std::move(update->notice);
    added = update->added;
    scanned = update->scanned;
    busy = update->busy;
    paused = update->paused;
    discovering = update->discovering;
    return true;
}
void Library::inspect(std::vector<std::string> paths) {
    if (paths.empty()) return;
    Request cmd{Op::Inspect, {}};
    cmd.paths = std::move(paths);
    worker_->post(std::move(cmd));
}
void Library::add(std::string path, Subfolders mode) {
    if (!path.empty()) addBatch({std::move(path)}, mode);
}
void Library::addBatch(std::vector<std::string> paths, Subfolders mode) {
    if (paths.empty()) return;
    Request cmd{Op::Add, {}};
    cmd.paths = std::move(paths);
    cmd.mode = mode;
    worker_->post(std::move(cmd));
}
const Folder* Library::folder(int id) const {
    const auto it = tree_->index.find(id);
    return it != tree_->index.end() ? &tree_->albums[it->second] : nullptr;
}
int Library::topLevel(const std::string& path) const {
    const auto dir = fs::u8path(path);
    for (const auto& folder : folders()) {
        if (folder.parent) continue;
        const auto root = fs::u8path(folder.path);
        if (!PathLess{}(root,dir) && !PathLess{}(dir,root)) return folder.id;
    }
    return 0;
}
bool Library::inBranch(int id, int ancestor) const {
    // Visible descendants form a contiguous span in preorder, even if folded.
    const auto a = tree_->index.find(ancestor), b = tree_->index.find(id);
    return a != tree_->index.end() && b != tree_->index.end() && b->second >= a->second &&
        b->second <= a->second + tree_->albums[a->second].descendants;
}
void Library::setScope(int id, bool include) { if (id > 0) worker_->post({Op::Scope, {}, id, include}); }
void Library::collapse(int id, bool closed) {
    if (id > 0) worker_->post({Op::Collapse, {}, id, closed});
}
void Library::exclude(int id, bool excluded) { if (id > 0) worker_->post({Op::Exclude, {}, id, excluded}); }
void Library::setAlbumName(int id, std::string name) {
    if (id <= 0) return;
    trim(name);
    worker_->post({Op::SetAlbumName, std::move(name), id});
}
void Library::remove(int id) { if (id > 0) worker_->post({Op::Remove, {}, id}); }
void Library::refresh(int id) { worker_->post({Op::Refresh, {}, id}); }
void Library::pause(bool hold) { worker_->post({Op::Pause, {}, 0, hold}); }
bool Library::isFavorite(const std::string& path) const {
    bool starred = favorites_.count(path) != 0;
    for (const auto& pending : pendingFavorites_) if (pending == path) starred = !starred;
    return starred;
}
void Library::favorite(const std::string& path) {
    if (worker_->post({Op::Favorite, path})) pendingFavorites_.push_back(path);
}
void Library::filter(int root, bool favorites, std::string query, Order order) {
    trim(query);
    std::replace(query.begin(), query.end(), '\\', '/');
    worker_->post({Op::Filter, std::move(query), root, favorites, 0, order});
}
} // namespace sprig
