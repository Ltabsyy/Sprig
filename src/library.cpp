// SPDX-License-Identifier: MIT
#include "library.hpp"
#include "diagnostics.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#include <sys/stat.h>
#endif

namespace sprig {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Error = std::error_code;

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

// Match canonical paths with the same case rules as the scanner, including
// when an existing album is reached through a differently cased parent.
struct PathLess {
    bool operator()(const fs::path& a, const fs::path& b) const {
#ifdef _WIN32
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
#else
        return a < b;
#endif
    }
};

bool contains(const fs::path& parent, const fs::path& child) {
    auto a = parent.begin(), b = child.begin();
    for (; a != parent.end(); ++a, ++b) {
        if (b == child.end()) return false;
#ifdef _WIN32
        if (CompareStringOrdinal(a->c_str(), -1, b->c_str(), -1, TRUE) != CSTR_EQUAL)
            return false;
#else
        if (*a != *b) return false;
#endif
    }
    return true;
}

bool supported(const fs::path& file) {
    auto ext = file.extension().u8string();
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    static const char* formats[] = {
        ".jpg", ".jpeg", ".jpe", ".jfif", ".png", ".bmp", ".gif", ".svg",
        ".webp", ".tif", ".tiff", ".heic", ".heif", ".avif"
    };
    return std::find(std::begin(formats), std::end(formats), ext) != std::end(formats);
}

struct FileStamp {
    std::int64_t ms, bytes;
    int owner = 0;
};

// Use OS timestamps to avoid rounding each file through two calls to now()
// (C++17 has no portable filesystem-clock to system-clock conversion).
enum class Kind { Skip, Failed, Directory, Image };

Kind classify(const fs::path& path, FileStamp& stamp) {
    if (path.filename().native().front() == '.') return Kind::Skip;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA entry{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &entry)) return Kind::Failed;
    if (entry.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_REPARSE_POINT))
        return Kind::Skip;
    if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return Kind::Directory;
    if (!supported(path)) return Kind::Skip;
    const auto& t = entry.ftLastWriteTime;
    const std::uint64_t ticks = (std::uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    stamp.ms = std::int64_t(ticks / 10000) - 11644473600000LL;
    stamp.bytes = (std::int64_t(entry.nFileSizeHigh) << 32) | entry.nFileSizeLow;
#else
    struct stat s{};
    if (::lstat(path.c_str(), &s) != 0) return Kind::Failed;
    if (S_ISDIR(s.st_mode)) return Kind::Directory;
    if (!S_ISREG(s.st_mode) || !supported(path)) return Kind::Skip;
#if defined(__APPLE__)
    const auto t = s.st_mtimespec;
#else
    const auto t = s.st_mtim;
#endif
    stamp.ms = t.tv_sec * 1000LL + t.tv_nsec / 1000000;
    stamp.bytes = s.st_size;
#endif
    return Kind::Image;
}

std::string localDay(std::int64_t ms) {
    const auto time = std::time_t(ms / 1000);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &time)) return "0000-00-00";
#else
    if (!localtime_r(&time, &tm)) return "0000-00-00";
#endif
    char buf[16]{};
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
    return buf;
}

struct Scan {
    int id = 0, scanned = 0;
    fs::path root;
    std::vector<fs::path> dirs;
    fs::directory_iterator current;
    std::unordered_map<std::string, FileStamp> previous;
    bool incomplete = false, first = true;
    Subfolders mode = Subfolders::Include;
};

// Only inspect the first level to decide whether to prompt. The normal
// scanner discovers all tree nodes in the same pass as their photos.
struct Discovery {
    std::vector<fs::path> dirs;
    fs::path dir;
    fs::directory_iterator current;
    std::vector<std::string> found;
    bool incomplete = false;
    int checked = 0;
    Clock::time_point progress = Clock::now();
};

// Keep directory monitoring bounded even when a user imports an entire disk.
// Windows can watch the whole tree with a single kernel notification. Elsewhere
// poll directory mtimes. Also use polling if the tree contains our own profile,
// so a database commit never starts another pass.
struct Watch {
    std::vector<std::pair<fs::path, fs::file_time_type>> directories;
#ifdef _WIN32
    HANDLE changes = INVALID_HANDLE_VALUE;
    ~Watch() { if (changes != INVALID_HANDLE_VALUE) FindCloseChangeNotification(changes); }
    void start(const fs::path& root, const fs::path& profile, bool recursive) {
        if (!contains(root, profile))
            changes = FindFirstChangeNotificationW(root.c_str(), recursive,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    }
#endif
    void add(const fs::path& path) {
#ifdef _WIN32
        if (changes != INVALID_HANDLE_VALUE) return;
#endif
        if (directories.size() >= 4096) return;
        Error ec;
        auto stamp = fs::last_write_time(path, ec);
        if (!ec) directories.emplace_back(path, stamp);
    }
    bool changed() {
#ifdef _WIN32
        if (changes != INVALID_HANDLE_VALUE)
            return WaitForSingleObject(changes, 0) != WAIT_TIMEOUT;
#endif
        for (const auto& pair : directories) {
            Error ec;
            if (fs::last_write_time(pair.first, ec) != pair.second || ec) return true;
        }
        return false;
    }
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

enum class Op { Add, Inspect, Scope, Collapse, CollapseAll, Exclude, SetAlbumName, Remove, Refresh, Pause, Favorite, Filter };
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
bool Folder::hasAlbumBelow(const std::vector<Folder>& folders) const {
    const auto dir = fs::u8path(path);
    for (const auto& f : folders)
        if (f.id != id && contains(dir, fs::u8path(f.path))) return true;
    return false;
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
    std::map<fs::path, int, PathLess> albumIds;
    std::deque<int> queued;
    std::deque<Discovery> discoveries;
    std::unordered_map<int, Watch> watches;
    std::unique_ptr<Scan> scan;
    Clock::time_point lastProgress{}, lastResults{};
    int completedPhotos = 0;
    std::shared_ptr<const Photos> visible;
    Request filter{Op::Filter, {}};
    bool paused = false, dirty = true, treeDirty = true;
    std::shared_ptr<const LegacyAlbum> legacy;
    std::thread thread;

    Worker(std::string path, std::function<void()> signal, std::shared_ptr<const LegacyAlbum> previous)
        : profile(fs::u8path(path)), wake(std::move(signal)), legacy(std::move(previous)),
          thread([this]{ run(); }) {}
    ~Worker() {
        SPRIG_LOG("index.stop");
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        cv.notify_one();
        SPRIG_LOG("index.join.begin");
        thread.join();
        SPRIG_LOG("index.join.end");
    }
    void post(Request cmd) {
        {
            std::lock_guard lock(mutex);
            if (cmd.op == Op::Filter) {
                cmd.serial = ++requestedFilter;
                if (!requests.empty() && requests.back().op == Op::Filter) requests.pop_back();
            }
            requests.push_back(std::move(cmd));
        }
        cv.notify_one();
    }
    void publish(std::string notice = {}, int added = 0, std::vector<std::string> choices = {}) {
        if (treeDirty) rebuildTree();
        {
            std::lock_guard lock(mutex);
            if (!pending) pending = std::make_unique<Snapshot>();
            pending->rows = visible;
            pending->serial = filter.serial;
            pending->tree = tree;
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
    void importPrevious() {
        // Only seed a new empty index. Keep parent roots when the old album
        // contained both a directory and one of its children.
        exec("BEGIN IMMEDIATE");
        Statement any(db, "SELECT id FROM roots LIMIT 1");
        if (any.next()) { exec("ROLLBACK"); return; }
        auto roots = legacy->roots;
        std::stable_sort(roots.begin(),roots.end(),[](const auto& a,const auto& b){return a.size()<b.size();});
        std::vector<std::pair<fs::path,int>> inserted;
        auto parent = [&](const fs::path& path){
            for (const auto& pair : inserted) if (contains(pair.first,path)) return pair.second;
            return 0;
        };
        Statement add(db, "INSERT INTO roots(path) VALUES(?)");
        for (const auto& root : roots) {
            const auto path = fs::u8path(root);
            if (parent(path) || contains(profile,path)) continue;
            add.bind(1,root);
            add.next();
            inserted.emplace_back(path,int(sqlite3_last_insert_rowid(db)));
        }
        // A scan updates file attributes without replacing the favorite bit.
        // Offline roots retain their favorites until they are reconnected.
        Statement star(db, "INSERT OR IGNORE INTO photos(path,root,modified,bytes,day,favorite)"
                           " VALUES(?,?,-1,0,'',1)");
        for (const auto& file : legacy->favorites) {
            auto path = fs::u8path(file);
            int id = parent(path);
            if (!id || !supported(path) || contains(profile,path)) continue;
            star.bind(1,file);
            star.bind(2,id);
            star.next();
        }
        exec("COMMIT");
    }
    void open() {
        fs::create_directories(profile);
        profile = fs::canonical(profile);
        const auto filename = (profile / "library-neo.sqlite").u8string();
        const int rc = sqlite3_open(filename.c_str(), &db);
        check(db, rc);
        sqlite3_busy_timeout(db, 3000);
        exec("PRAGMA foreign_keys=ON; PRAGMA temp_store=MEMORY; PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
             "CREATE TABLE IF NOT EXISTS roots(id INTEGER PRIMARY KEY AUTOINCREMENT,path TEXT UNIQUE NOT NULL);"
             "CREATE TABLE IF NOT EXISTS album_names(root INTEGER PRIMARY KEY REFERENCES roots(id) ON DELETE CASCADE,"
             "name TEXT NOT NULL);"
             "CREATE TABLE IF NOT EXISTS local_albums(root INTEGER PRIMARY KEY REFERENCES roots(id) ON DELETE CASCADE);"
             "CREATE TABLE IF NOT EXISTS tree_nodes(root INTEGER PRIMARY KEY REFERENCES roots(id) ON DELETE CASCADE,"
             "source INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,parent INTEGER REFERENCES roots(id) ON DELETE CASCADE,"
             "scope INTEGER NOT NULL DEFAULT -1,collapsed INTEGER NOT NULL DEFAULT 0,excluded INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS by_source ON tree_nodes(source);"
             "CREATE INDEX IF NOT EXISTS by_parent ON tree_nodes(parent);"
             "CREATE TEMP VIEW suppressed AS WITH RECURSIVE hidden(id) AS ("
             "SELECT root FROM tree_nodes WHERE excluded=1 UNION SELECT n.root FROM tree_nodes n JOIN hidden h ON n.parent=h.id"
             ") SELECT id FROM hidden;"
             "CREATE TABLE IF NOT EXISTS excluded_stars(path TEXT PRIMARY KEY,root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE);"
             "CREATE TABLE IF NOT EXISTS photos(path TEXT PRIMARY KEY,root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,"
             "modified INTEGER NOT NULL,bytes INTEGER NOT NULL,day TEXT NOT NULL,favorite INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS by_root ON photos(root);"
             "CREATE INDEX IF NOT EXISTS by_modified ON photos(modified DESC,path);"
             "CREATE TRIGGER IF NOT EXISTS restore_excluded_star AFTER INSERT ON photos "
             "WHEN EXISTS(SELECT 1 FROM excluded_stars WHERE path=NEW.path) BEGIN "
             "UPDATE photos SET favorite=1 WHERE path=NEW.path;"
             "DELETE FROM excluded_stars WHERE path=NEW.path; END");
        if (legacy) { importPrevious(); legacy.reset(); }
        Statement roots(db, "SELECT id,path,name,l.root,t.source,t.parent,t.scope,t.collapsed,t.excluded,"
                            "(SELECT COUNT(*) FROM photos WHERE root=id) FROM roots "
                            "LEFT JOIN album_names a ON a.root=id LEFT JOIN local_albums l ON l.root=id "
                            "LEFT JOIN tree_nodes t ON t.root=id ORDER BY id");
        while (roots.next()) {
            const auto mode = roots.number(4) ? Subfolders::Tree :
                roots.number(3) ? Subfolders::Ignore : Subfolders::Include;
            auto& f = registerFolder(int(roots.number(0)), roots.text(1), mode, int(roots.number(5)));
            if (!roots.text(2).empty()) f.name = roots.text(2);
            if (mode == Subfolders::Tree) f.scope = int(roots.number(6));
            f.collapsed = roots.number(7) != 0;
            f.excluded = roots.number(8) != 0;
            f.direct = int(roots.number(9));
        }
        reload();
        publish();
    }
    void reload() {
        if (!dirty || filter.serial != requestedFilter) return;
        const auto active = folders.find(filter.id);
        const bool subtree = active != folders.end() && active->second.mode == Subfolders::Tree && active->second.aggregate();
        std::string sql;
        if (subtree) sql = branch;
        sql += "SELECT path,day,modified,bytes,favorite,root FROM photos WHERE ";
        if (filter.id) sql += subtree ? "root IN (SELECT id FROM branch) AND " : "root=?1 AND ";
        sql += "root NOT IN (SELECT id FROM suppressed) AND (?2=0 OR favorite=1) AND "
            "(?3='' OR instr(day,?3)>0 OR instr(lower(replace(path,'\\','/')),lower(?3))>0 "
            "OR root IN (WITH RECURSIVE named(id) AS ("
            "SELECT root FROM album_names WHERE instr(lower(replace(name,'\\','/')),lower(?3))>0 "
            "UNION SELECT n.root FROM tree_nodes n JOIN named ON n.parent=named.id) SELECT id FROM named)) ";
        const auto order = filter.order;
        if (order.key == SortKey::Modified)
            sql += order.ascending ? "ORDER BY modified ASC,path DESC" : "ORDER BY modified DESC,path";
        Statement q(db, sql.c_str());
        q.bind(1, filter.id);
        q.bind(2, filter.flag);
        q.bind(3, filter.value);
        auto rows = std::make_shared<Photos>();
        if (visible) rows->reserve(visible->size());
        while (q.next()) {
            if (filter.serial != requestedFilter) return;
            auto path = q.text(0);
            auto name = path.substr(path.find_last_of("/\\") + 1);
            rows->push_back({std::move(path), std::move(name), q.text(1), q.number(2),
                std::uint64_t(q.number(3)), q.number(4) != 0, int(q.number(5))});
        }
        if (order.key == SortKey::Name) {
            std::sort(rows->begin(), rows->end(), nameLess<Photo>);
            if (!order.ascending) std::reverse(rows->begin(), rows->end());
        }
        if (filter.serial != requestedFilter) return;
        visible = std::move(rows);
        dirty = false;
    }
    void schedule(int id) {
        if (std::find(queued.begin(), queued.end(), id) == queued.end()) queued.push_back(id);
    }
    // Each image has exactly one owner. Scope is a query on these edges,
    // independent of whether the user has folded a branch in the sidebar.
    static constexpr auto branch =
        "WITH RECURSIVE branch(id) AS (SELECT ?1 UNION ALL SELECT n.root FROM tree_nodes n JOIN branch b ON n.parent=b.id) ";

    Folder& registerFolder(int id, const std::string& path, Subfolders mode, int parent) {
        auto& f = folders[id];
        f.id = id;
        f.path = path;
        f.name = f.folderName();
        f.mode = mode;
        f.parent = parent;
        f.source = parent ? folders.at(parent).source : id;
        f.depth = parent ? folders.at(parent).depth+1 : 0;
        albumIds.emplace(fs::u8path(path), id);
        if (!parent) queued.push_back(id);
        treeDirty = true;
        return f;
    }
    void rebuildTree() {
        auto result = std::make_shared<Tree>();
        std::unordered_map<int, std::vector<int>> children;
        // Parents always precede their children in insertion order. Aggregate
        // counts from the leaves upwards without asking SQLite once per node.
        for (auto& pair : folders) {
            auto& f = pair.second;
            f.total = f.indexed = f.direct;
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
        int folded = -1;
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
            if (f.depth <= folded) folded = -1;
            if (folded < 0) {
                result->sidebar.push_back(result->albums.size());
                if (f.collapsed) folded = f.depth;
            }
            result->index.emplace(f.id, result->albums.size());
            result->albums.push_back(f);
            push(f.id);
        }
        tree = std::move(result);
        treeDirty = false;
    }
    void setAlbumName(int id, const std::string& name) {
        auto& f = folders.at(id);
        const auto original = f.folderName();
        const bool reset = name.empty() || name == original;
        const auto& display = reset ? original : name;
        if (f.name == display) return;
        Statement q(db, reset ? "DELETE FROM album_names WHERE root=?"
                              : "INSERT INTO album_names(root,name) VALUES(?,?) "
                                "ON CONFLICT(root) DO UPDATE SET name=excluded.name");
        q.bind(1, id);
        if (!reset) q.bind(2, name);
        q.next();
        f.name = display;
        treeDirty = true;
        if (!filter.value.empty()) dirty = true;
    }
    int insertAlbum(const std::string& path, Subfolders mode, int parent = 0) {
        Statement q(db, "INSERT INTO roots(path) VALUES(?)");
        q.bind(1, path);
        q.next();
        const int id = int(sqlite3_last_insert_rowid(db));
        auto& f = registerFolder(id, path, mode, parent);
        if (mode == Subfolders::Tree) {
            Statement node(db, "INSERT INTO tree_nodes(root,source,parent) VALUES(?,?,NULLIF(?,0))");
            node.bind(1, id);
            node.bind(2, f.source);
            node.bind(3, parent);
            node.next();
        } else if (mode == Subfolders::Ignore) {
            Statement local(db, "INSERT INTO local_albums(root) VALUES(?)");
            local.bind(1, id);
            local.next();
        }
        return id;
    }
    // Called only when a photo is found. Retain intermediate folders, but
    // never create rows for empty branches or unrelated files.
    int ensureNode(fs::path dir) {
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
            Statement q(db, "UPDATE tree_nodes SET scope=? WHERE root=?");
            q.bind(1, include);
            q.bind(2, id);
            q.next();
            f.scope = include;
            treeDirty = true;
            if (filter.id == id) dirty = true;
            return;
        }
        if (include == f.aggregate()) return;
        if (include && f.hasAlbumBelow(tree->albums))
            return publish("下级目录已有相册，无法合并扫描。");
        stopScan(id);
        exec("BEGIN IMMEDIATE");
        Statement scope(db, include ? "DELETE FROM local_albums WHERE root=?"
                                    : "INSERT INTO local_albums(root) VALUES(?)");
        scope.bind(1, id);
        scope.next();
        if (!include) {
            // A standalone album may stop scanning its subfolders entirely.
            // Keep their stars even when the drive is offline.
            auto prefix = f.path;
            const std::string sep(1, char(fs::path::preferred_separator));
            if (prefix.back() != sep.front()) prefix += sep;
            Statement save(db, "INSERT OR REPLACE INTO excluded_stars(path,root) SELECT path,root FROM photos "
                               "WHERE root=? AND favorite=1 AND instr(substr(path,length(?)+1),?)>0");
            Statement remove(db, "DELETE FROM photos WHERE root=? AND instr(substr(path,length(?)+1),?)>0");
            for (auto q : {&save, &remove}) {
                q->bind(1, id);
                q->bind(2, prefix);
                q->bind(3, sep);
                q->next();
            }
            f.direct -= sqlite3_changes(db);
            dirty = true;
        }
        exec("COMMIT");
        f.mode = include ? Subfolders::Include : Subfolders::Ignore;
        treeDirty = true;
        schedule(id);
    }
    void collapse(int id, bool value, bool all) {
        if (folders.at(id).mode != Subfolders::Tree) return;
        const auto sql = all ? std::string(branch)+"UPDATE tree_nodes SET collapsed=?2 WHERE root IN (SELECT id FROM branch)"
                             : "UPDATE tree_nodes SET collapsed=?2 WHERE root=?1";
        Statement q(db, sql.c_str());
        q.bind(1, id);
        q.bind(2, value);
        q.next();
        if (all) {
            Statement nodes(db, (std::string(branch)+"SELECT id FROM branch").c_str());
            nodes.bind(1, id);
            while (nodes.next()) folders.at(int(nodes.number(0))).collapsed = value;
        } else folders.at(id).collapsed = value;
        treeDirty = true;
    }
    void exclude(Folder& f, bool value) {
        if (!f.parent || f.excluded == value) return;
        Statement q(db, "UPDATE tree_nodes SET excluded=? WHERE root=?");
        q.bind(1, value);
        q.bind(2, f.id);
        q.next();
        f.excluded = value;
        if (value && filter.id && contains(fs::u8path(f.path), fs::u8path(folders.at(filter.id).path)))
            filter.id = f.source;
        // Interrupt an in-flight walk before it can enter an excluded folder.
        if (!value || (scan && scan->id == f.source)) {
            stopScan(f.source);
            schedule(f.source);
        }
        dirty = treeDirty = true;
    }
    void remove(int id) {
        if (folders.at(id).parent) return;
        stopScan(id);
        queued.erase(std::remove(queued.begin(), queued.end(), id), queued.end());
        // Delete all owners, including suppressed branches, in one transaction.
        exec("BEGIN IMMEDIATE");
        Statement q(db, "DELETE FROM roots WHERE id=?");
        for (auto it = folders.begin(); it != folders.end();) {
            const auto& f = it->second;
            if (f.source != id) { ++it; continue; }
            if (filter.id == f.id) filter.id = 0;
            q.bind(1, f.id);
            q.next();
            forgotten.push_back(f.id);
            albumIds.erase(fs::u8path(f.path));
            it = folders.erase(it);
        }
        exec("COMMIT");
        dirty = treeDirty = true;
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
    // A recursive source owns the entire subtree even when some branches
    // are folded or excluded. A shallow source owns only its own directory.
    int coveredBy(fs::path dir) const {
        bool exact = true;
        for (;;) {
            const auto it = albumIds.find(dir);
            if (it != albumIds.end()) {
                const auto& f = folders.at(it->second);
                if (f.mode != Subfolders::Ignore || exact) return f.source;
            }
            if (!dir.has_relative_path()) return 0;
            dir = dir.parent_path();
            exact = false;
        }
    }
    void add(const std::string& path, Subfolders mode) {
        auto root = checkedRoot(path);
        if (root.empty()) return;
        if (int existing = coveredBy(root))
            return publish("已在索引范围内 · " + folders.at(existing).name, existing);
        if (mode != Subfolders::Ignore && Folder{0, root.u8string()}.hasAlbumBelow(tree->albums))
            return publish("下级目录已有相册，请选择仅当前文件夹。");
        exec("BEGIN IMMEDIATE");
        const int id = insertAlbum(root.u8string(), mode);
        exec("COMMIT");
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
                if (int id = coveredBy(d.dir)) {
                    publish("已在索引范围内 · " + folders.at(id).name, id);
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
        case Op::CollapseAll:
            collapse(cmd.id, cmd.flag, cmd.op == Op::CollapseAll);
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
            else for (const auto& [id, f] : folders) if (!f.parent) schedule(id);
            break;
        case Op::Pause:
            paused = cmd.flag;
            break;
        case Op::Favorite: {
            Statement q(db, "UPDATE photos SET favorite=1-favorite WHERE path=? AND root NOT IN (SELECT id FROM suppressed)");
            q.bind(1, cmd.value);
            q.next();
            if (!sqlite3_changes(db)) return publish("请先将图片所在的文件夹添加到相册。");
            dirty = true;
            break;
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
        scan = std::make_unique<Scan>();
        auto& s = *scan;
        s.id = queued.front();
        SPRIG_LOG("scan.begin id=%d",s.id);
        queued.pop_front();
        const auto& folder = folders.at(s.id);
        s.root = fs::u8path(folder.path);
        s.mode = folder.mode;
        s.dirs.push_back(s.root);
        watches.erase(s.id);
#ifdef _WIN32
        watches[s.id].start(s.root, profile, s.mode != Subfolders::Ignore);
#endif
        Statement q(db, s.mode == Subfolders::Tree ?
            "SELECT path,modified,bytes,root FROM photos WHERE root IN (SELECT root FROM tree_nodes WHERE source=?) "
            "AND root NOT IN (SELECT id FROM suppressed)" :
            "SELECT path,modified,bytes,root FROM photos WHERE root=?");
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
            Statement del(db, "DELETE FROM photos WHERE root=? AND path=?");
            for (const auto& old : s.previous) {
                auto& owner = folders.at(old.second.owner);
                del.bind(1, owner.id);
                del.bind(2, old.first);
                del.next();
                --owner.direct;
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
                Statement prune(db, "DELETE FROM roots WHERE id=?");
                for (int id : empty) {
                    if (filter.id == id) filter.id = s.id;
                    prune.bind(1, id);
                    prune.next();
                    forgotten.push_back(id);
                    albumIds.erase(fs::u8path(folders.at(id).path));
                    folders.erase(id);
                }
            }
            exec("COMMIT");
            treeDirty = true;
            if (viewing(s.id)) dirty = true;
        }
        const bool incomplete = s.incomplete && online;
        const bool force = queued.empty() || incomplete || (filter.id && viewing(s.id));
        completedPhotos += s.scanned;
        SPRIG_LOG("scan.end id=%d files=%d online=%d incomplete=%d",s.id,s.scanned,int(online),int(incomplete));
        scan.reset();
        if (queued.empty()) completedPhotos = 0;
        scanProgress(force, incomplete);
    }
    void tick() {
        if (!scan) begin();
        auto& s = *scan;
        const auto start = Clock::now();
        std::vector<std::pair<std::string, FileStamp>> changes;
        for (int n = 0; n < (s.first ? 96 : 1024) && Clock::now()-start < 30ms; ++n) {
            Error ec;
            if (s.current == fs::directory_iterator{}) {
                if (s.dirs.empty()) break;
                auto dir = std::move(s.dirs.back());
                s.dirs.pop_back();
                watches[s.id].add(dir);
                s.current = fs::directory_iterator(dir, ec);
                if (ec) s.incomplete = true;
                continue;
            }
            auto path = s.current->path();
            s.current.increment(ec);
            if (ec) s.incomplete = true;
            FileStamp file{};
            switch (classify(path, file)) {
            case Kind::Failed: s.incomplete = true; break;
            case Kind::Skip: break;
            case Kind::Directory:
                if (s.mode == Subfolders::Ignore || contains(profile, path)) break;
                if (auto it = albumIds.find(path); it != albumIds.end() && folders.at(it->second).excluded) break;
                s.dirs.push_back(std::move(path));
                break;
            case Kind::Image: {
                ++s.scanned;
                auto key = path.u8string();
                auto it = s.previous.find(key);
                if (it != s.previous.end()) file.owner = it->second.owner;
                if (it == s.previous.end() || it->second.ms != file.ms || it->second.bytes != file.bytes)
                    changes.emplace_back(std::move(key), file);
                if (it != s.previous.end()) s.previous.erase(it);
                break;
            }
            }
        }
        if (!changes.empty()) {
            exec("BEGIN IMMEDIATE");
            Statement upsert(db, "INSERT INTO photos(path,root,modified,bytes,day) VALUES(?,?,?,?,?) "
                "ON CONFLICT(path) DO UPDATE SET modified=excluded.modified,bytes=excluded.bytes,day=excluded.day");
            std::string_view previousDir;
            int currentOwner = s.id;
            for (const auto& pair : changes) {
                int owner = pair.second.owner;
                if (!owner) {
                    if (s.mode == Subfolders::Tree) {
                        // Paths in this batch are stable and files from a
                        // directory arrive together, so resolve its id once.
                        const std::string_view file = pair.first;
                        const auto dir = file.substr(0, file.rfind(char(fs::path::preferred_separator))+1);
                        if (dir != previousDir) {
                            currentOwner = ensureNode(fs::u8path(pair.first).parent_path());
                            previousDir = dir;
                        }
                    }
                    owner = currentOwner;
                    ++folders.at(owner).direct;
                    treeDirty = true;
                }
                upsert.bind(1, pair.first);
                upsert.bind(2, owner);
                upsert.bind(3, pair.second.ms);
                upsert.bind(4, pair.second.bytes);
                upsert.bind(5, localDay(pair.second.ms));
                upsert.next();
            }
            exec("COMMIT");
            if (viewing(s.id)) dirty = true;
        }
        if (s.dirs.empty() && s.current == fs::directory_iterator{}) return finish();
        s.first = false;
        scanProgress(false);
    }
    void monitor() {
        for (const auto& [id, f] : folders) {
            if (f.parent) continue;
            Error ec;
            if (fs::is_directory(fs::u8path(f.path), ec) == f.offline ||
                (!f.offline && watches[f.id].changed())) schedule(f.id);
        }
    }
    void run() {
        try {
            SPRIG_LOG("index.open.begin");
            open();
            SPRIG_LOG("index.open.end albums=%zu",folders.size());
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
            SPRIG_LOG("index.error sqlite=%d",db?sqlite3_extended_errcode(db):-1);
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
        if (db) {
            SPRIG_LOG("index.close.begin");
            const int status = sqlite3_close(db);
            SPRIG_LOG("index.close.end sqlite=%d",status);
            (void)status;
        }
    }
};

Library::Library(std::string profile, std::function<void()> wake,
                 std::shared_ptr<const LegacyAlbum> legacy)
    : worker_(std::make_unique<Worker>(std::move(profile), std::move(wake), std::move(legacy))) {}
Library::~Library() = default;

bool Library::poll() {
    std::unique_ptr<Worker::Snapshot> update;
    {
        std::lock_guard lock(worker_->mutex);
        update.swap(worker_->pending);
    }
    if (!update) return false;
    ready = true;
    if (update->rows && visible_ != update->rows && update->serial == worker_->requestedFilter) {
        visible_ = std::move(update->rows);
        ++revision;
    }
    tree_ = std::move(update->tree);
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
bool Library::inBranch(int id, int ancestor) const {
    // Visible descendants form a contiguous span in preorder, even if folded.
    const auto a = tree_->index.find(ancestor), b = tree_->index.find(id);
    return a != tree_->index.end() && b != tree_->index.end() && b->second >= a->second &&
        b->second <= a->second + tree_->albums[a->second].descendants;
}
void Library::setScope(int id, bool include) { if (id > 0) worker_->post({Op::Scope, {}, id, include}); }
void Library::collapse(int id, bool closed, bool subtree) {
    if (id > 0) worker_->post({subtree ? Op::CollapseAll : Op::Collapse, {}, id, closed});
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
void Library::favorite(std::string path) { worker_->post({Op::Favorite, std::move(path)}); }
void Library::filter(int root, bool favorites, std::string query, Order order) {
    trim(query);
    std::replace(query.begin(), query.end(), '\\', '/');
    worker_->post({Op::Filter, std::move(query), root, favorites, 0, order});
}
} // namespace sprig
