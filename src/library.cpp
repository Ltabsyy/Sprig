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

enum class Op { Add, Scope, Collapse, Reveal, Exclude, ExcludeChildren, RestoreAll, SetAlbumName, Remove, Refresh, Pause, Favorite, Filter, Gallery };
struct Request {
    Op op;
    std::string value;
    int id = 0;
    bool flag = false;
    std::uint64_t serial = 0;
    Order order;
    std::vector<std::string> paths;
    std::vector<int> children;
    Library::ReceiveList receive;
    bool aggregate=false;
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
        std::vector<std::pair<ReceiveList,PhotoList>> galleries;
        std::shared_ptr<const Cards> cards;
        std::uint64_t exclusionRevision = 0;
        std::string notice;
        std::uint64_t serial = 0;
        int added = 0, scanned = 0;
        bool busy = false, paused = false;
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
    std::shared_ptr<const Cards> cards = std::make_shared<Cards>();
    std::uint64_t exclusionRevision = 0;
    std::unordered_set<int> staleCovers;
    std::unordered_map<int, Card> matches;
    bool cardsDirty = false;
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
    void publish(std::string notice = {}, int added = 0,
                 std::optional<bool> favoriteResult = {}, ReceiveList receive = {}, PhotoList rows = {}) {
        if (treeDirty) rebuildTree();
        if (cardsDirty) buildCards();
        {
            std::lock_guard lock(mutex);
            if (!pending) pending = std::make_unique<Snapshot>();
            pending->rows = visible;
            pending->serial = filter.serial;
            pending->tree = tree;
            pending->cards = cards;
            if (pending->exclusionRevision!=exclusionRevision) pending->galleries.clear();
            pending->exclusionRevision = exclusionRevision;
            if (receive) pending->galleries.emplace_back(std::move(receive),std::move(rows));
            if (refreshedFavorites) {
                // A rescan or removal already accounts for all earlier toggles.
                pending->favorites = std::move(refreshedFavorites);
                std::fill(pending->applyToggle.begin(), pending->applyToggle.end(), false);
            }
            if (favoriteResult.has_value()) pending->applyToggle.push_back(*favoriteResult);
            pending->forgotten.insert(pending->forgotten.end(), forgotten.begin(), forgotten.end());
            forgotten.clear();
            pending->busy = scan || !queued.empty();
            pending->paused = paused;
            pending->scanned = completedPhotos + (scan ? scan->scanned : 0);
            if (!notice.empty()) pending->notice = std::move(notice);
            if (added) pending->added = added;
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
        const bool firstTreeLayout = [&]{
            Statement version(db, "PRAGMA user_version");
            return version.next() && version.number(0)==0;
        }();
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
            if (f.parent && f.direct) staleCovers.insert(f.id);
        }
        if (firstTreeLayout) {
            // Retain the effective view, even if a later scan changes the direct count.
            // Match the generated label against the actual path, never split an alias.
            exec("BEGIN IMMEDIATE");
            Statement save(db, "UPDATE albums SET name=?,scope=? WHERE id=?");
            for (auto& [id,f] : folders) {
                const bool automatic = f.scope < 0;
                if (automatic) f.scope = int(!f.direct);
                if (f.depth > 1) {
                    auto relative = fs::u8path(f.path).lexically_relative(fs::u8path(folders.at(f.source).path)).generic_u8string();
                    std::replace(relative.begin(), relative.end(), '/', '-');
                    if (f.name == relative) f.name = f.defaultName;
                }
                if (automatic || f.depth>1) save.run(f.name, f.scope, id);
            }
            exec("PRAGMA user_version=1; COMMIT");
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
        cardsDirty = true;
        matches.clear();
        if (auto rows = selectPhotos(filter)) {
            visible = std::move(rows);
            dirty = false;
        }
    }
    PhotoList selectPhotos(const Request& selection) {
        const bool grid = selection.op==Op::Filter;
        const auto active = folders.find(selection.id);
        if (!grid && selection.id && (active==folders.end() || !tree->index.count(selection.id))) return {};
        const bool sameScope = active==folders.end() || grid || active->second.aggregate()==selection.aggregate;
        const auto order = selection.order;
        const bool gallery = !selection.flag && selection.value.empty();
        // A tab can keep a previous album alive. Reuse its exact ordering
        // until the index changes, without keeping any closed tabs in memory.
        if (gallery && sameScope) {
            galleries.erase(std::remove_if(galleries.begin(), galleries.end(),
                [](const Gallery& g){ return g.rows.expired(); }), galleries.end());
            for (const auto& g : galleries) {
                if (g.album != selection.id || g.order.key != order.key || g.order.ascending != order.ascending) continue;
                if (auto rows = g.rows.lock()) return rows;
            }
        }
        const bool subtree = active != folders.end() && active->second.mode == Subfolders::Tree &&
            (grid ? active->second.aggregate() : selection.aggregate);
        const bool findChildren = grid && active != folders.end() && !subtree && !gallery;
        const bool recursive = subtree || findChildren;
        std::string sql;
        if (recursive) sql = branch;
        sql += "SELECT path,day,modified,bytes,";
        sql += selection.id ? "album" : "MIN(album)";
        sql += " FROM photos p JOIN visible_members m ON m.photo=p.id WHERE 1 ";
        if (selection.id) sql += recursive ? "AND album IN (SELECT id FROM branch) " : "AND album=?1 ";
        if (selection.flag) sql += "AND favorite=1 ";
        if (!selection.value.empty())
            sql += "AND (instr(day,?2)>0 OR instr(lower(replace(path,'\\','/')),lower(?2))>0 "
                "OR album IN (WITH RECURSIVE named(id) AS ("
                "SELECT id FROM albums WHERE instr(lower(replace(name,'\\','/')),lower(?2))>0 "
                "UNION SELECT a.id FROM albums a JOIN named ON a.parent=named.id) SELECT id FROM named)) ";
        // Both keys identify the same photo. Let SQLite group via the smaller
        // starred index in Favorites, or by membership in All Photos.
        if (!selection.id) sql += selection.flag ? "GROUP BY p.id " : "GROUP BY m.photo ";
        if (order.key == SortKey::Modified)
            sql += order.ascending ? "ORDER BY modified ASC,path DESC" : "ORDER BY modified DESC,path";
        Statement q(db, sql.c_str());
        if (selection.id) q.bind(1, selection.id);
        if (!selection.value.empty()) q.bind(2, selection.value);
        auto rows = std::make_shared<Photos>();
        if (gallery) {
            if (active != folders.end()) rows->reserve(subtree ? active->second.total : active->second.direct);
            else if (visible) rows->reserve(visible->size());
        }
        while (q.next()) {
            if (grid && selection.serial != requestedFilter) return {};
            auto path = q.text(0);
            const int album = int(q.number(4));
            if (findChildren && album != selection.id) {
                // The left tree remains unfiltered. The card represents matching
                // photos under the first child, including deeper descendants.
                int child = album;
                while (folders.at(child).parent != selection.id) child = folders.at(child).parent;
                auto& hit = matches[child];
                hit.id = child;
                ++hit.count;
                consider(hit.cover, path, q.number(2), q.number(3));
                continue;
            }
            auto name = path.substr(path.find_last_of("/\\") + 1);
            rows->push_back({std::move(path), std::move(name), q.text(1), q.number(2),
                std::uint64_t(q.number(3)), album});
        }
        if (order.key == SortKey::Name) {
            std::sort(rows->begin(), rows->end(), nameLess<Photo>);
            if (!order.ascending) std::reverse(rows->begin(), rows->end());
        }
        if (grid && selection.serial != requestedFilter) return {};
        if (gallery && sameScope) galleries.push_back({selection.id, order, rows});
        return rows;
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
            f.depth = p.depth + 1;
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
    static bool newer(const std::shared_ptr<const Photo>& current, const std::string& path, std::int64_t ms) {
        return !current || ms > current->modified || (ms == current->modified && path < current->path);
    }
    static void consider(std::shared_ptr<const Photo>& cover, const std::string& path,
                         std::int64_t ms, std::uint64_t bytes) {
        if (newer(cover, path, ms)) cover = std::make_shared<Photo>(Photo{path, {}, {}, ms, bytes});
    }
    void refreshCovers() {
        if (staleCovers.empty()) return;
        // Seek by membership first. A global modification-time scan for every
        // small album becomes quadratic when a library has many directories.
        Statement last(db, "SELECT path,modified,bytes FROM album_photos m CROSS JOIN photos p ON p.id=m.photo "
                           "WHERE album=? AND hidden=0 ORDER BY modified DESC,path LIMIT 1");
        for (int id : staleCovers) {
            auto it = folders.find(id);
            if (it==folders.end() || !it->second.parent) continue;
            auto& cover = it->second.cover;
            cover.reset();
            last.bind(1,id);
            while (last.next()) consider(cover,last.text(0),last.number(1),last.number(2));
        }
        staleCovers.clear();
    }
    void buildCards() {
        cardsDirty = false;
        auto list = std::make_shared<Cards>();
        if (filter.id && tree && tree->index.count(filter.id) && !folders.at(filter.id).aggregate()) {
            if (auto it = tree->children.find(filter.id); it != tree->children.end()) {
                for (int id : it->second) {
                    const auto& f = tree->albums[tree->index.at(id)];
                    if (filter.value.empty() && !filter.flag) list->push_back({id, f.total, f.cover});
                    else if (auto hit = matches.find(id); hit != matches.end()) list->push_back(hit->second);
                }
            }
        }
        cards = std::move(list);
    }
    void rebuildTree() {
        refreshCovers();
        auto result = std::make_shared<Tree>();
        auto& children = result->children;
        for (auto& [id,f] : folders) {
            f.total = f.direct;
            f.indexed = f.direct + f.hidden;
            f.nodes = 1;
            f.descendants = 0;
            f.offline = folders.at(f.source).offline;
        }
        // Owners keep only their own cover. Aggregate counts and references to
        // descendant covers on the immutable snapshot, never duplicating pixels.
        for (auto it = folders.rbegin(); it != folders.rend(); ++it) {
            auto& f = it->second;
            if (!f.parent) continue;
            auto& parent = folders.at(f.parent);
            parent.indexed += f.indexed;
            parent.nodes += f.nodes;
            if (f.excluded || !f.total) continue;
            parent.total += f.total;
            parent.descendants += f.descendants+1;
        }
        std::vector<int> stack;
        for (auto it=folders.rbegin();it!=folders.rend();++it) {
            const auto& f=it->second;
            if (!f.parent) stack.push_back(f.id);
            else if (f.excluded) result->exclusions.push_back(f);
            else if (f.total) children[f.parent].push_back(f.id);
        }
        std::size_t foldedUntil = 0;
        while (!stack.empty()) {
            const auto& f = folders.at(stack.back());
            stack.pop_back();
            const auto pos = result->albums.size();
            if (!f.parent) result->roots.push_back(pos);
            if (pos >= foldedUntil) {
                result->sidebar.push_back(pos);
                if (f.collapsed) foldedUntil = pos + f.descendants + 1;
            }
            result->index.emplace(f.id, pos);
            result->albums.push_back(f);
            if (!f.descendants) continue;
            auto& list = children.at(f.id);
            std::sort(list.begin(), list.end(), [&](int a, int b) {
                return nameLess(folders.at(a), folders.at(b));
            });
            stack.insert(stack.end(), list.rbegin(), list.rend());
        }
        for (auto it=result->albums.rbegin();it!=result->albums.rend();++it) {
            if (!it->parent || !it->cover) continue;
            auto& parent = result->albums[result->index.at(it->parent)];
            if (newer(parent.cover,it->cover->path,it->cover->modified)) parent.cover=it->cover;
        }
        tree = std::move(result);
        treeDirty = false;
        cardsDirty = true;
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
    int insertAlbum(std::string path, int parent = 0) {
        auto f = makeFolder(std::move(path), Subfolders::Tree, parent);
        f.name = f.defaultName;
        Statement q(db, "INSERT INTO albums(path,name,mode,source,parent,scope,collapsed) VALUES(?,?,?,NULLIF(?,0),NULLIF(?,0),0,1)");
        q.run(f.path, f.name, int(f.mode), f.source, parent);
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
            id = insertAlbum(it->u8string(), id);
        return id;
    }
    void stopScan(int id) {
        if (scan && scan->id == id) scan.reset();
        watches.erase(id);
    }
    // A current merged album can acquire a tree without changing photo ids.
    // Move memberships in place, so the last-link deletion trigger never fires.
    void makeTree(Folder& f, bool aggregate) {
        exec("BEGIN IMMEDIATE");
        Statement files(db,"SELECT p.path,m.photo FROM album_photos m CROSS JOIN photos p ON p.id=m.photo "
                           "WHERE m.album=? AND m.photo>? ORDER BY m.photo LIMIT 512");
        Statement move(db,"UPDATE album_photos SET album=?,hidden=0 WHERE album=? AND photo=?");
        const auto root = fs::u8path(f.path);
        std::int64_t after=0;
        std::vector<std::pair<std::int64_t,int>> moves;
        f.direct+=f.hidden;
        // Finish each read cursor before changing its table. Advancing by
        // photo ID bounds the temporary storage even for very large albums.
        for (;;) {
            files.bind(1,f.id);
            files.bind(2,after);
            moves.clear();
            int n=0;
            while (files.next()) {
                ++n;
                after=files.number(1);
                const auto dir=fs::u8path(files.text(0)).parent_path();
                if (dir!=root) moves.emplace_back(after,ensureNode(f.id,dir));
            }
            for (auto [photo,id] : moves) {
                const auto count=move.run(id,f.id,photo);
                folders.at(id).direct+=count;
                f.direct-=count;
                staleCovers.insert(id);
            }
            if (n<512) break;
        }
        f.hidden=0;
        f.mode=Subfolders::Tree;
        f.scope=int(aggregate);
        Statement(db,"UPDATE albums SET mode=?,scope=? WHERE id=?").run(int(f.mode),f.scope,f.id);
        exec("COMMIT");
        treeDirty=true;
        invalidateGalleries();
    }
    void setScope(Folder& f, bool include) {
        if (f.aggregate()==include) return;
        if (f.mode!=Subfolders::Tree) {
            stopScan(f.id);
            makeTree(f,include);
            schedule(f.id);
            return;
        }
        updateAlbum("UPDATE albums SET scope=? WHERE id=?", f.id, include);
        f.scope = int(include);
        galleries.erase(std::remove_if(galleries.begin(), galleries.end(),
            [&](const Gallery& g){ return g.album==f.id; }), galleries.end());
        if (filter.id == f.id) dirty = true;
    }
    void collapse(int id, bool value) {
        auto& f = folders.at(id);
        if (f.mode != Subfolders::Tree || f.collapsed == value) return;
        updateAlbum("UPDATE albums SET collapsed=? WHERE id=?", id, value);
        f.collapsed = value;
    }
    void visibilityChanged(int source) {
        // Global views and this source may have lost or gained members.
        // Unrelated albums keep their cached order and any open filmstrips.
        auto affected = [&](int id) {
            auto it = folders.find(id);
            return it == folders.end() || it->second.source == source;
        };
        galleries.erase(std::remove_if(galleries.begin(), galleries.end(),
            [&](const Gallery& g){return affected(g.album);}), galleries.end());
        if (affected(filter.id)) dirty = true;
        ++exclusionRevision;
        if (auto it=folders.find(source); it!=folders.end()) it->second.exclusionRevision=exclusionRevision;
        treeDirty = true;
    }
    void exclusions(const Request& cmd) {
        const auto& target = folders.at(cmd.id);
        const int source = target.source;
        const bool exclude = cmd.op == Op::ExcludeChildren || (cmd.op == Op::Exclude && cmd.flag);
        std::vector<int> affected;
        if (cmd.op==Op::Exclude) {
            if (target.parent && target.excluded!=exclude) affected.push_back(cmd.id);
        } else if (cmd.op==Op::RestoreAll) {
            for (const auto& [id,f] : folders)
                if (f.source==source && f.excluded) affected.push_back(id);
        } else {
            // Only affect the visible siblings confirmed by the user. New
            // directories discovered while this request waits stay visible.
            for (int id:cmd.children)
                if (tree->index.count(id) && folders.at(id).parent==cmd.id) affected.push_back(id);
        }
        if (affected.empty()) return;
        exec("BEGIN IMMEDIATE");
        Statement change(db,"UPDATE albums SET excluded=? WHERE id=?");
        for (int id : affected) {
            change.run(exclude,id);
            folders.at(id).excluded=exclude;
        }
        exec("COMMIT");
        if (exclude && filter.id) {
            for (int id=filter.id;id;id=folders.at(id).parent)
                if (folders.at(id).excluded) filter.id=folders.at(id).parent;
        }
        // Interrupt an in-flight walk before it can enter an excluded branch.
        if (!exclude || (scan && scan->id == source)) {
            stopScan(source);
            schedule(source);
        }
        visibilityChanged(source);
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
        visibilityChanged(id);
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
        Statement files(db, "SELECT id,path,modified,bytes FROM photos WHERE path>=? AND path<? ORDER BY path");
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
                if (file.find(dotDir,prefix.size()-1)!=std::string::npos)
                    continue;
                if (file.compare(0,last,previousDir)!=0) {
                    previousDir = file.substr(0,last);
                    owner = ensureNode(id,fs::u8path(previousDir));
                }
            } else owner = id;
            if (link.run(owner, files.number(0))) {
                auto& f=folders.at(owner);
                ++f.direct;
                if (f.parent) consider(f.cover,file,files.number(2),files.number(3));
                linked = true;
            }
        }
        if (linked) invalidateGalleries();
    }
    void add(const std::string& path) {
        auto root = checkedRoot(path);
        if (root.empty()) return;
        if (auto it = roots.find(root); it != roots.end())
            return publish("已添加为顶层相册 · " + folders.at(it->second).name, it->second);
        exec("BEGIN IMMEDIATE");
        const int id = insertAlbum(root.u8string());
        linkExisting(id);
        exec("COMMIT");
        reload();
        publish({}, id);
    }
    void handle(Request cmd) {
        // A filesystem refresh may have pruned the selected node while the
        // UI was posting a command. Never apply it to a different album.
        if (cmd.op!=Op::Gallery && cmd.id && !folders.count(cmd.id)) {
            if (cmd.op != Op::Filter) return publish();
            cmd.id = 0;
        }
        switch (cmd.op) {
        case Op::Add:
            for (const auto& path : cmd.paths) add(path);
            return;
        case Op::Scope:
            setScope(folders.at(cmd.id), cmd.flag);
            break;
        case Op::Collapse:
            collapse(cmd.id, cmd.flag);
            break;
        case Op::Reveal:
            for (int id=folders.at(cmd.id).parent;id;id=folders.at(id).parent) collapse(id,false);
            break;
        case Op::Exclude:
        case Op::ExcludeChildren:
        case Op::RestoreAll:
            exclusions(cmd);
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
            return publish(changed ? "" : "请先将图片所在的文件夹添加到相册。", 0, changed);
        }
        case Op::Gallery:
            if (cmd.serial==exclusionRevision) {
                auto rows=selectPhotos(cmd);
                publish({},0,{},std::move(cmd.receive),std::move(rows));
            }
            return;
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
                if (owner.cover && owner.cover->path==old.first) staleCovers.insert(owner.id);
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
        if (online && !s.incomplete && source.mode==Subfolders::Include) makeTree(source,true);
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
            Statement insert(db, "INSERT INTO photos(path,modified,bytes,day) VALUES(?,?,?,?) ON CONFLICT(path) DO NOTHING");
            Statement update(db, "UPDATE photos SET modified=?1,bytes=?2,day=?3 WHERE path=?4 AND (modified<>?1 OR bytes<>?2)");
            Statement link(db, "INSERT OR IGNORE INTO album_photos(album,photo) SELECT ?,id FROM photos WHERE path=?");
            Statement owners(db, "SELECT album FROM album_photos WHERE photo=(SELECT id FROM photos WHERE path=?)");
            std::string_view previousDir;
            int currentOwner = s.id;
            for (const auto& [path, stamp] : changes) {
                const auto day = localDay(stamp.ms);
                // A new membership can also change an existing file. Refresh
                // its other covers before linking it to this source.
                if (stamp.owner || !insert.run(path, stamp.ms, stamp.bytes, day)) {
                    if (update.run(stamp.ms, stamp.bytes, day, path)) {
                        owners.bind(1,path);
                        while (owners.next()) staleCovers.insert(int(owners.number(0)));
                        treeDirty = true;
                    }
                    if (stamp.owner) continue;
                }
                if (s.mode == Subfolders::Tree) {
                    // Consecutive files from one directory share their album.
                    const std::string_view file = path;
                    const auto dir = file.substr(0, file.rfind(char(fs::path::preferred_separator))+1);
                    if (dir != previousDir) {
                        currentOwner = ensureNode(s.id, fs::u8path(path).parent_path());
                        previousDir = dir;
                    }
                }
                auto& folder=folders.at(currentOwner);
                folder.direct += link.run(currentOwner,path);
                if (folder.parent) consider(folder.cover,path,stamp.ms,stamp.bytes);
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
                    if (paused || (!scan && queued.empty())) {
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
                if (!paused && (scan || !queued.empty())) tick();
            }
        } catch (const std::exception& error) {
            {
                std::lock_guard lock(mutex);
                stop = true;
                requests.clear();
            }
            scan.reset();
            queued.clear();
            // A failed transaction may have modified the working tree. Keep
            // the last complete snapshot until the database is opened again.
            if (!tree) tree = std::make_shared<Tree>();
            treeDirty = cardsDirty = false;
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
    if (tree_ != update->tree) ++treeRevision;
    tree_ = std::move(update->tree);
    exclusionRevision = update->exclusionRevision;
    if (update->serial == worker_->requestedFilter) cards_ = std::move(update->cards);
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
    message = std::move(update->notice);
    added = update->added;
    for (auto& [receive,rows] : update->galleries) receive(std::move(rows));
    scanned = update->scanned;
    busy = update->busy;
    paused = update->paused;
    return true;
}
void Library::add(std::string path) {
    if (!path.empty()) addBatch({std::move(path)});
}
void Library::addBatch(std::vector<std::string> paths) {
    if (paths.empty()) return;
    Request cmd{Op::Add, {}};
    cmd.paths = std::move(paths);
    worker_->post(std::move(cmd));
}
const std::vector<int>& Library::children(int id) const {
    static const std::vector<int> empty;
    const auto it = tree_->children.find(id);
    return it == tree_->children.end() || !folder(id) ? empty : it->second;
}
const Folder* Library::folder(int id) const {
    const auto it = tree_->index.find(id);
    return it != tree_->index.end() ? &tree_->albums[it->second] : nullptr;
}
int Library::topLevel(const std::string& path) const {
    auto dir = fs::u8path(path).lexically_normal();
    if (!dir.has_filename() && dir.has_relative_path()) dir = dir.parent_path();
    for (auto index : roots()) {
        const auto& folder = folders()[index];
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
void Library::reveal(int id) { if (id > 0) worker_->post({Op::Reveal, {}, id}); }
void Library::excludeChildren(int id) {
    if (children(id).empty()) return;
    Request cmd{Op::ExcludeChildren, {}, id};
    cmd.children=children(id);
    worker_->post(std::move(cmd));
}
void Library::restoreAll(int id) { if (id > 0) worker_->post({Op::RestoreAll, {}, id}); }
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
void Library::refreshGallery(View view, ReceiveList receive) {
    trim(view.query);
    std::replace(view.query.begin(), view.query.end(), '\\', '/');
    Request cmd{Op::Gallery, std::move(view.query), view.album, view.favorites, exclusionRevision, view.order};
    cmd.aggregate=view.aggregate;
    cmd.receive=std::move(receive);
    worker_->post(std::move(cmd));
}
void Library::filter(int root, bool favorites, std::string query, Order order) {
    trim(query);
    std::replace(query.begin(), query.end(), '\\', '/');
    worker_->post({Op::Filter, std::move(query), root, favorites, 0, order});
}
} // namespace sprig
