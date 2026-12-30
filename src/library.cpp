// SPDX-License-Identifier: MIT
#include "library.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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
    std::unordered_set<fs::path> otherRoots;
    fs::directory_iterator current;
    std::unordered_map<std::string, FileStamp> previous;
    bool incomplete = false, first = true, changed = false;
    Clock::time_point lastProgress = Clock::now(), lastResults = lastProgress;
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
    void start(const fs::path& root, const fs::path& profile) {
        if (!contains(root, profile))
            changes = FindFirstChangeNotificationW(root.c_str(), TRUE,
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
bool naturalLess(std::string_view a, std::string_view b) {
    auto x = a, y = b;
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
    return a < b;
}

bool nameLess(const Photo& a, const Photo& b) {
    return a.name == b.name ? a.path < b.path : naturalLess(a.name, b.name);
}

void trim(std::string& value) {
    constexpr auto spaces = " \r\n\t";
    value.erase(0, value.find_first_not_of(spaces));
    value.erase(value.find_last_not_of(spaces) + 1);
}

enum class Op { Add, SetAlbumName, Exclude, Restore, Remove, Refresh, Pause, Favorite, Filter, ShowTree, TrackBranches };
struct Request {
    Op op;
    std::string value;
    int id = 0;
    bool flag = false;
    std::uint64_t serial = 0;
    Order order;
    FolderScope scope;
};

constexpr char separator = char(fs::path::preferred_separator);
std::string directoryPrefix(std::string path) {
    if (!path.empty() && path.back() != separator) path += separator;
    return path;
}

void indexDirectory(AlbumFolders& dirs, std::size_t prefix, const std::string& path,
                    std::size_t slash, std::int64_t modified, std::int64_t bytes) {
    auto relative = slash < prefix ? std::string{} : path.substr(prefix, slash - prefix);
    if (separator != '/') std::replace(relative.begin(), relative.end(), separator, '/');
    auto& entry = dirs[relative];
    if (!entry.direct++ || entry.cover.modified < modified) {
        entry.cover.path = path;
        entry.cover.modified = modified;
        entry.cover.bytes = std::uint64_t(bytes);
    }
}

// Count files once at their containing directory. In reverse path order every
// child precedes its parent, including parents without any files of their own.
void finishDirectories(AlbumFolders& dirs) {
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
        auto& [path, dir] = *it;
        dir.total += dir.direct;
        // Siblings share the prefix, so compare just their display names.
        const auto start = path.empty() ? 0 : path.size() + 1;
        std::sort(dir.children.begin(), dir.children.end(), [start](std::string_view a, std::string_view b) {
            return naturalLess(a.substr(start), b.substr(start));
        });
        if (path.empty()) continue;
        const auto pos = path.rfind('/');
        auto& parent = dirs[pos == std::string::npos ? "" : path.substr(0, pos)];
        parent.children.push_back(path);
        parent.total += dir.total;
        if (parent.cover.path.empty() || parent.cover.modified < dir.cover.modified)
            parent.cover = dir.cover;
    }
}
} // namespace

std::string Folder::folderName() const {
    auto leaf = fs::u8path(path).filename().u8string();
    return leaf.empty() ? path : leaf;
}

// The scanner stores one photo per path. Visibility belongs to each
// containing album independently, including explicitly added descendants.
struct Library::Exclusions {
    using Native = fs::path::string_type;
    using View = std::basic_string_view<fs::path::value_type>;
    struct Album {
        Native root;
        std::vector<std::string> rules;
        std::vector<Native> prefixes;
        bool hides(View path) const {
            auto end = std::upper_bound(prefixes.begin(), prefixes.end(), path, less);
            return end != prefixes.begin() && covers(*std::prev(end), path);
        }
    };
    std::map<int, Album> albums;

    static Native key(const std::string& path) {
        auto s = fs::u8path(path).make_preferred().native();
        if (s.empty() || s.back() != fs::path::preferred_separator) s += fs::path::preferred_separator;
        return s;
    }
    static int compare(View a, View b) {
#ifdef _WIN32
        return CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) - CSTR_EQUAL;
#else
        return a.compare(b);
#endif
    }
    static bool less(View a, View b) { return compare(a, b) < 0; }
    static bool covers(View prefix, View path) {
        return path.size() >= prefix.size() && compare(prefix, path.substr(0, prefix.size())) == 0;
    }
    Exclusions(sqlite3* db, const std::vector<Folder>& folders) {
        Statement q(db, "SELECT root,path FROM exclusions");
        while (q.next()) albums[int(q.number(0))].rules.push_back(q.text(1));
        if (albums.empty()) return;
        for (const auto& folder : folders) {
            auto& album = albums[folder.id];
            album.root = key(folder.path);
            std::sort(album.rules.begin(), album.rules.end(), naturalLess);
            auto& prefixes = album.prefixes;
            for (const auto& relative : album.rules) prefixes.push_back(album.root + key(relative));
            // Collapse redundant prefixes within this album only. Keep the
            // original rules so restoring a parent preserves child exclusions.
            std::sort(prefixes.begin(), prefixes.end(), less);
            std::size_t used = 0;
            for (std::size_t i = 0; i < prefixes.size(); ++i) {
                if (used && covers(prefixes[used-1], prefixes[i])) continue;
                if (i != used) prefixes[used] = std::move(prefixes[i]);
                ++used;
            }
            prefixes.resize(used);
        }
    }
    bool matches(const std::string& absolute, int album, int owner = 0) const {
        // The database knows one containing album, so the common unfiltered
        // case needs neither a path conversion nor a walk of the other roots.
        if (album || owner) {
            const auto it = albums.find(album ? album : owner);
            if (it == albums.end() || it->second.prefixes.empty()) return false;
            if (album) return it->second.hides(key(absolute));
        }
        const auto path = key(absolute);
        bool found = false;
        for (const auto& entry : albums) {
            const auto& candidate = entry.second;
            if (!covers(candidate.root, path)) continue;
            if (!candidate.hides(path)) return false;
            found = true;
        }
        return found;
    }
};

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
        std::shared_ptr<const AlbumFolders> directories;
        std::shared_ptr<const Exclusions> exclusions;
        Trees trees;
        std::vector<Folder> roots;
        std::string notice;
        std::uint64_t serial = 0;
        int added = 0, scanned = 0;
        bool busy = false, paused = false;
    };
    std::unique_ptr<Snapshot> pending;

    // Only touched from the index thread.
    sqlite3* db = nullptr;
    std::vector<Folder> folders;
    std::deque<int> queued;
    std::unordered_map<int, Watch> watches;
    std::unique_ptr<Scan> scan;
    std::shared_ptr<const Photos> visible;
    std::shared_ptr<const AlbumFolders> directories;
    std::shared_ptr<const Exclusions> exclusions;
    Trees trees;
    Request filter{Op::Filter, {}};
    bool paused = false, dirty = true, trackBranches = false;
    std::shared_ptr<const LegacyAlbum> legacy;
    std::thread thread;

    Worker(std::string path, std::function<void()> signal, std::shared_ptr<const LegacyAlbum> previous)
        : profile(fs::u8path(path)), wake(std::move(signal)), legacy(std::move(previous)),
          thread([this]{ run(); }) {}
    ~Worker() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        cv.notify_one();
        thread.join();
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
    void publish(std::string notice = {}, int added = 0) {
        {
            std::lock_guard lock(mutex);
            if (!pending) pending = std::make_unique<Snapshot>();
            pending->rows = visible;
            pending->directories = directories;
            pending->exclusions = exclusions;
            pending->trees = trees;
            pending->serial = filter.serial;
            pending->roots = folders;
            pending->busy = scan || !queued.empty();
            pending->paused = paused;
            pending->scanned = scan ? scan->scanned : 0;
            if (!notice.empty()) pending->notice = std::move(notice);
            if (added) pending->added = added;
        }
        if (wake) wake();
    }
    void exec(const char* sql) {
        check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
    }
    void importPrevious() {
        // Preserve explicitly selected roots, including a parent and child.
        exec("BEGIN IMMEDIATE");
        Statement any(db, "SELECT id FROM roots LIMIT 1");
        if (any.next()) { exec("ROLLBACK"); return; }
        std::vector<std::pair<fs::path,int>> inserted;
        Statement add(db, "INSERT INTO roots(path) VALUES(?)");
        for (const auto& root : legacy->roots) {
            const auto path = fs::u8path(root);
            if (contains(profile,path) || std::any_of(inserted.begin(),inserted.end(),[&](const auto& pair){
                return contains(pair.first,path) && contains(path,pair.first);
            })) continue;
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
            int id = 0;
            std::size_t longest = 0;
            for (const auto& [root,owner] : inserted) {
                if (root.native().size()>longest && contains(root,path)) {
                    id = owner;
                    longest = root.native().size();
                }
            }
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
             "CREATE TABLE IF NOT EXISTS exclusions(root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,"
             "path TEXT NOT NULL,PRIMARY KEY(root,path)) WITHOUT ROWID;"
             "CREATE TABLE IF NOT EXISTS photos(path TEXT PRIMARY KEY,root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,"
             "modified INTEGER NOT NULL,bytes INTEGER NOT NULL,day TEXT NOT NULL,favorite INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS by_root ON photos(root);"
             "CREATE INDEX IF NOT EXISTS by_modified ON photos(modified DESC,path);"
             // Each file has a single scanning owner. A manually added album
             // includes itself and every independently added root below it.
             "CREATE TEMP TABLE members(album INTEGER,owner INTEGER,PRIMARY KEY(album,owner)) WITHOUT ROWID");
        if (legacy) { importPrevious(); legacy.reset(); }
        Statement roots(db, "SELECT id,path,name FROM roots LEFT JOIN album_names ON root=id ORDER BY id");
        while (roots.next()) addRoot(int(roots.number(0)), roots.text(1), roots.text(2));
        loadExclusions();
        reload();
        publish();
    }
    void reload(bool reuseDirectories = false) {
        if (!dirty || filter.serial != requestedFilter) return;
        // A custom album name matches only the photos visible in that album.
        // Keep these matches separate from path/date hits, which can come
        // from any visible album, even one sharing the same scanning owner.
        std::vector<std::pair<int,int>> aliases;
        if (!filter.value.empty()) {
            Statement names(db, "SELECT owner,album FROM members JOIN album_names ON album=root "
                                "WHERE instr(lower(replace(name,'\\','/')),lower(?))>0");
            names.bind(1, filter.value);
            while (names.next()) aliases.emplace_back(int(names.number(0)), int(names.number(1)));
        }
        const char* direct = "(instr(day,?3)>0 OR instr(lower(replace(path,'\\','/')),lower(?3))>0)";
        std::string sql = "SELECT path,day,modified,bytes,favorite,root";
        if (!aliases.empty()) sql.append(",").append(direct);
        sql += " FROM photos WHERE (?1=0 OR root IN (SELECT owner FROM members WHERE album=?1)) "
               "AND (?2=0 OR favorite=1) ";
        if (!filter.value.empty() && aliases.empty()) sql.append("AND ").append(direct).append(" ");
        const auto order = filter.order;
        if (order.key == SortKey::Modified)
            sql += order.ascending ? "ORDER BY modified ASC,path DESC" : "ORDER BY modified DESC,path";
        Statement q(db, sql.c_str());
        q.bind(1, filter.id);
        q.bind(2, filter.flag);
        if (!filter.value.empty()) q.bind(3, filter.value);
        auto rows = std::make_shared<Photos>();
        auto dirs = reuseDirectories ? nullptr : std::make_shared<AlbumFolders>();
        std::string prefix;
        if (filter.id) {
            for (const auto& f : folders) if (f.id == filter.id) prefix = directoryPrefix(f.path);
            if (dirs) dirs->try_emplace("");
        }
        const auto& scope = filter.scope;
        auto selected = prefix;
        if (!scope.path.empty()) {
            selected += scope.path;
            if (separator != '/') std::replace(selected.begin(), selected.end(), '/', separator);
            selected += separator;
        }
        while (q.next()) {
            if (filter.serial != requestedFilter) return;
            auto path = q.text(0);
            const int owner = int(q.number(5));
            if (exclusions && exclusions->matches(path, filter.id, owner)) continue;
            if (!aliases.empty() && !q.number(6)) {
                const auto visibleAlias = [&](const auto& alias) {
                    return alias.first == owner && (!exclusions || !exclusions->matches(path, alias.second));
                };
                if (std::none_of(aliases.begin(), aliases.end(), visibleAlias)) continue;
            }
            const auto slash = path.rfind(separator);
            if (dirs && filter.id)
                indexDirectory(*dirs, prefix.size(), path, slash, q.number(2), q.number(3));
            if (filter.id && scope.active() && (path.compare(0, selected.size(), selected) != 0 ||
                (scope.directOnly && slash + 1 != selected.size()))) continue;
            auto name = path.substr(slash + 1);
            rows->push_back({std::move(path), std::move(name), q.text(1), q.number(2),
                std::uint64_t(q.number(3)), q.number(4) != 0, owner});
        }
        if (dirs) finishDirectories(*dirs);
        if (order.key == SortKey::Name) {
            std::sort(rows->begin(), rows->end(), nameLess);
            if (!order.ascending) std::reverse(rows->begin(), rows->end());
        }
        if (filter.serial != requestedFilter) return;
        visible = std::move(rows);
        if (dirs) directories = std::move(dirs);
        dirty = false;
        if (filter.value.empty() && !filter.flag) {
            auto tree = trees.find(filter.id);
            if (tree != trees.end()) tree->second = directories;
        }
    }
    std::shared_ptr<const AlbumFolders> loadTree(const Folder& album) {
        // A nested scope only filters photo rows. Its directory map already
        // covers the entire album unless a search or favorite filter is active.
        if (!dirty && filter.id == album.id && filter.value.empty() && !filter.flag)
            return directories;
        auto dirs = std::make_shared<AlbumFolders>();
        dirs->try_emplace("");
        const auto prefix = directoryPrefix(album.path).size();
        Statement q(db, "SELECT path,modified,bytes FROM photos "
                        "WHERE root IN (SELECT owner FROM members WHERE album=?)");
        q.bind(1, album.id);
        while (q.next()) {
            auto path = q.text(0);
            if (exclusions && exclusions->matches(path, album.id)) continue;
            indexDirectory(*dirs, prefix, path, path.rfind(separator), q.number(1), q.number(2));
        }
        finishDirectories(*dirs);
        return dirs;
    }
    bool hasChildren(const Folder& album) {
        // Stop at the first visible descendant. A collapsed album needs no
        // directory map, cover photos or filesystem walk to draw its arrow.
        const auto prefix = directoryPrefix(album.path).size();
        Statement q(db, "SELECT path FROM photos WHERE root IN (SELECT owner FROM members WHERE album=?)");
        q.bind(1, album.id);
        while (q.next()) {
            auto path = q.text(0);
            if (path.find(separator, prefix) == std::string::npos) continue;
            if (!exclusions || !exclusions->matches(path, album.id)) return true;
        }
        return false;
    }
    void refreshTree(Folder& album) {
        auto tree = trees.find(album.id);
        if (tree != trees.end()) tree->second = loadTree(album);
        if (trackBranches)
            album.hasChildren = tree != trees.end() ? tree->second->size() > 1 : hasChildren(album);
    }
    void loadExclusions() {
        auto next = std::make_shared<Exclusions>(db, folders);
        exclusions = next->albums.empty() ? nullptr : std::move(next);
        dirty = true;
    }
    void updateExclusions(const Request& cmd) {
        if (cmd.op == Op::Restore) {
            Statement del(db, "DELETE FROM exclusions WHERE root=?1 AND (?2='' OR path=?2)");
            del.bind(1, cmd.id);
            del.bind(2, cmd.value);
            del.next();
            if (!sqlite3_changes(db)) return;
        } else {
            auto album = std::find_if(folders.begin(), folders.end(), [&](const auto& f){return f.id == cmd.id;});
            if (album == folders.end() || cmd.value.empty()) return;
            // Validate against the full directory index, independently of
            // search terms, sort order and the visible slice of the tree.
            const auto dirs = loadTree(*album);
            if (!dirs->count(cmd.value)) return;
            Statement add(db, "INSERT OR IGNORE INTO exclusions(root,path) VALUES(?,?)");
            add.bind(1, cmd.id);
            if (cmd.flag) {
                const auto slash = cmd.value.rfind('/');
                const auto& parent = dirs->at(slash == std::string::npos ? "" : cmd.value.substr(0, slash));
                exec("BEGIN IMMEDIATE");
                for (const auto& child : parent.children) {
                    add.bind(2, child);
                    add.next();
                }
                exec("COMMIT");
            } else {
                add.bind(2, cmd.value);
                add.next();
            }
        }
        loadExclusions();
    }
    void endScan() {
        // A separately indexed child can belong to several open ancestors.
        // Refresh those once per changed scan, including interrupted scans.
        if (scan->changed && (trackBranches || !trees.empty())) {
            for (auto& album : folders)
                if (contains(fs::u8path(album.path), scan->root)) refreshTree(album);
        }
        scan.reset();
    }
    void schedule(int id) {
        if (std::find(queued.begin(), queued.end(), id) == queued.end()) queued.push_back(id);
    }
    void addRoot(int id, const std::string& path, const std::string& name = {}) {
        Statement link(db, "INSERT INTO members(album,owner) VALUES(?,?)");
        auto include = [&](int album, int owner) {
            link.bind(1, album);
            link.bind(2, owner);
            link.next();
        };
        include(id,id);
        const auto root = fs::u8path(path);
        for (const auto& f : folders) {
            const auto other = fs::u8path(f.path);
            if (contains(root,other)) include(id,f.id);
            else if (contains(other,root)) include(f.id,id);
        }
        folders.push_back({id, path, name});
        if (name.empty()) folders.back().name = folders.back().folderName();
        schedule(id);
    }
    void setAlbumName(int id, const std::string& name) {
        auto folder = std::find_if(folders.begin(), folders.end(), [id](const Folder& f){ return f.id == id; });
        if (folder == folders.end()) return;
        const auto original = folder->folderName();
        const bool reset = name.empty() || name == original;
        const auto& display = reset ? original : name;
        if (folder->name == display) return;
        Statement q(db, reset ? "DELETE FROM album_names WHERE root=?"
                              : "INSERT INTO album_names(root,name) VALUES(?,?) "
                                "ON CONFLICT(root) DO UPDATE SET name=excluded.name");
        q.bind(1, id);
        if (!reset) q.bind(2, name);
        q.next();
        folder->name = display;
        // A rename only affects the visible photo list during a search.
        if (!filter.value.empty()) dirty = true;
    }
    int parentOf(const fs::path& path, int except = 0) const {
        const Folder* nearest = nullptr;
        for (const auto& f : folders)
            if (f.id != except && (!nearest || f.path.size() > nearest->path.size()) &&
                contains(fs::u8path(f.path),path)) nearest = &f;
        return nearest ? nearest->id : 0;
    }
    // The boundaries of the parent's walk changed. A partially completed
    // walk still holds the old list of directories and deletion candidates.
    void restart(int parent) {
        if (!parent) return;
        if (scan && scan->id == parent) endScan();
        schedule(parent);
    }
    void add(const std::string& path) {
        Error ec;
        auto root = fs::canonical(fs::u8path(path), ec);
        if (ec || !fs::is_directory(root, ec)) return publish("文件夹不可访问，请检查权限或连接。");
        if (contains(profile, root))
            return publish("不能将枝头的数据目录添加到相册。");
        const int parent = parentOf(root);
        for (const auto& f : folders)
            if (f.id == parent && contains(root,fs::u8path(f.path)))
                return publish("已添加此文件夹 · " + f.name, f.id);
        exec("BEGIN IMMEDIATE");
        Statement q(db, "INSERT INTO roots(path) VALUES(?)");
        q.bind(1, root.u8string());
        q.next();
        const int id = int(sqlite3_last_insert_rowid(db));
        if (parent) {
            // Move ownership, never copy a photo or reset its favorite bit.
            // Include the separator so "Trip" cannot match "Trip 2".
            Statement move(db, "UPDATE photos SET root=? WHERE root=? AND instr(path,?)=1");
            move.bind(1,id);
            move.bind(2,parent);
            move.bind(3,directoryPrefix(root.u8string()));
            move.next();
        }
        addRoot(id, root.u8string());
        exec("COMMIT");
        // A new root can make photos visible in All Photos even if the
        // parent's exclusion list has not changed.
        if (exclusions) loadExclusions();
        restart(parent);
        dirty = true;
        reload();
        // The new root may already contain photos indexed through its parent.
        if (trackBranches) refreshTree(folders.back());
        publish({}, id);
    }
    void handle(Request cmd) {
        const auto previousExclusions = exclusions;
        // A different view of the same search can share counts and covers.
        const bool reuse = cmd.op == Op::Filter && !dirty && cmd.id == filter.id &&
                           cmd.flag == filter.flag && cmd.value == filter.value;
        switch (cmd.op) {
        case Op::TrackBranches:
            trackBranches = cmd.flag;
            for (auto& album : folders)
                album.hasChildren = trackBranches && hasChildren(album);
            return publish();
        case Op::ShowTree:
            if (!cmd.flag) trees.erase(cmd.id);
            else if (!trees.count(cmd.id)) {
                for (const auto& album : folders)
                    if (album.id == cmd.id) trees.emplace(cmd.id, loadTree(album));
            }
            return publish();
        case Op::Add:
            return add(cmd.value);
        case Op::SetAlbumName:
            setAlbumName(cmd.id, cmd.value);
            break;
        case Op::Exclude:
        case Op::Restore:
            updateExclusions(cmd);
            break;
        case Op::Remove: {
            const auto it = std::find_if(folders.begin(),folders.end(),[&](const auto& f){return f.id == cmd.id;});
            if (it == folders.end()) break;
            const int parent = parentOf(fs::u8path(it->path),cmd.id);
            exec("BEGIN IMMEDIATE");
            if (parent) {
                Statement move(db, "UPDATE photos SET root=? WHERE root=?");
                move.bind(1,parent);
                move.bind(2,cmd.id);
                move.next();
            }
            Statement unlink(db, "DELETE FROM members WHERE album=?1 OR owner=?1");
            unlink.bind(1,cmd.id);
            unlink.next();
            Statement q(db, "DELETE FROM roots WHERE id=?");
            q.bind(1, cmd.id);
            q.next();
            exec("COMMIT");
            trees.erase(cmd.id);
            if (scan && scan->id == cmd.id) endScan();
            restart(parent);
            watches.erase(cmd.id);
            queued.erase(std::remove(queued.begin(), queued.end(), cmd.id), queued.end());
            folders.erase(it);
            if (exclusions) loadExclusions();
            if (filter.id == cmd.id) { filter.id = 0; filter.scope = {}; }
            dirty = true;
            break;
        }
        case Op::Refresh: {
            Statement q(db,"SELECT owner FROM members WHERE album=?1 OR (?1=0 AND album=owner)");
            q.bind(1,cmd.id);
            while (q.next()) schedule(int(q.number(0)));
            break;
        }
        case Op::Pause:
            paused = cmd.flag;
            break;
        case Op::Favorite: {
            Statement q(db, "UPDATE photos SET favorite=1-favorite WHERE path=?");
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
        reload(reuse);
        if (previousExclusions != exclusions && cmd.op != Op::Remove) {
            // Only the album that owns this rule needs a new tree.
            for (auto& f : folders)
                if (f.id == cmd.id) refreshTree(f);
        }
        publish();
    }
    void begin() {
        scan = std::make_unique<Scan>();
        auto& s = *scan;
        s.id = queued.front();
        queued.pop_front();
        for (const auto& f : folders) {
            if (f.id == s.id) s.root = fs::u8path(f.path);
            else s.otherRoots.insert(fs::u8path(f.path));
        }
        s.dirs.push_back(s.root);
        watches.erase(s.id);
#ifdef _WIN32
        watches[s.id].start(s.root, profile);
#endif
        Statement q(db, "SELECT path,modified,bytes FROM photos WHERE root=?");
        q.bind(1, s.id);
        while (q.next()) s.previous.emplace(q.text(0), FileStamp{q.number(1), q.number(2)});
    }
    void finish() {
        auto& s = *scan;
        Error ec;
        const bool online = fs::is_directory(s.root, ec);
        for (auto& f : folders) if (f.id == s.id) f.offline = !online;
        // A failed or interrupted walk cannot prove any files have disappeared.
        if (online && !s.incomplete && !s.previous.empty()) {
            exec("BEGIN IMMEDIATE");
            Statement del(db, "DELETE FROM photos WHERE root=? AND path=?");
            del.bind(1, s.id);
            for (const auto& old : s.previous) {
                del.bind(2, old.first);
                del.next();
            }
            exec("COMMIT");
            dirty = s.changed = true;
        }
        const bool incomplete = s.incomplete;
        reload();
        endScan();
        publish(incomplete && online ? "部分目录无法读取，已保留上次索引。" : "");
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
                if (!contains(profile, path) && !s.otherRoots.count(path))
                    s.dirs.push_back(std::move(path));
                break;
            case Kind::Image: {
                ++s.scanned;
                auto key = path.u8string();
                auto it = s.previous.find(key);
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
            upsert.bind(2, s.id);
            for (const auto& pair : changes) {
                upsert.bind(1, pair.first);
                upsert.bind(3, pair.second.ms);
                upsert.bind(4, pair.second.bytes);
                upsert.bind(5, localDay(pair.second.ms));
                upsert.next();
            }
            exec("COMMIT");
            dirty = s.changed = true;
        }
        if (s.dirs.empty() && s.current == fs::directory_iterator{}) return finish();
        const auto now = Clock::now();
        const bool publishBatch = dirty && (s.first || now - s.lastResults >= 500ms);
        if (publishBatch) {
            reload();
            s.lastResults = Clock::now();
            s.first = false;
        }
        if (publishBatch || now - s.lastProgress >= 150ms) {
            publish();
            s.lastProgress = now;
        }
    }
    void monitor() {
        for (const auto& f : folders) {
            Error ec;
            if (fs::is_directory(fs::u8path(f.path), ec) == f.offline ||
                (!f.offline && watches[f.id].changed())) schedule(f.id);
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
            scan.reset();
            queued.clear();
            publish(std::string("索引无法读写，请检查权限与磁盘空间并重启。") + error.what());
        }
        if (db) sqlite3_close(db);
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
        directories_ = std::move(update->directories);
        ++revision;
    }
    trees_ = std::move(update->trees);
    if (exclusions_ != update->exclusions) {
        exclusions_ = std::move(update->exclusions);
        ++exclusionRevision;
    }
    folders_ = std::move(update->roots);
    message = std::move(update->notice);
    added = update->added;
    scanned = update->scanned;
    busy = update->busy;
    paused = update->paused;
    return true;
}
void Library::add(std::string path) { if (!path.empty()) worker_->post({Op::Add, std::move(path)}); }
void Library::setAlbumName(int id, std::string name) {
    trim(name);
    worker_->post({Op::SetAlbumName, std::move(name), id});
}
void Library::remove(int id) { worker_->post({Op::Remove, {}, id}); }
void Library::exclude(int album, std::string relative, bool siblings) {
    worker_->post({Op::Exclude, std::move(relative), album, siblings});
}
void Library::restore(int album, std::string relative) {
    worker_->post({Op::Restore, std::move(relative), album});
}
const std::vector<std::string>& Library::excluded(int album) const {
    static const std::vector<std::string> empty;
    if (!exclusions_) return empty;
    const auto it = exclusions_->albums.find(album);
    return it == exclusions_->albums.end() ? empty : it->second.rules;
}
bool Library::isExcluded(const std::string& absolute, int album) const {
    return exclusions_ && exclusions_->matches(absolute, album);
}
void Library::refresh(int id) { worker_->post({Op::Refresh, {}, id}); }
void Library::pause(bool hold) { worker_->post({Op::Pause, {}, 0, hold}); }
void Library::favorite(std::string path) { worker_->post({Op::Favorite, std::move(path)}); }
void Library::trackBranches(bool enabled) { worker_->post({Op::TrackBranches, {}, 0, enabled}); }
void Library::showTree(int root, bool show) { worker_->post({Op::ShowTree, {}, root, show}); }
std::shared_ptr<const AlbumFolders> Library::tree(int root) const {
    const auto it = trees_.find(root);
    return it == trees_.end() ? nullptr : it->second;
}
void Library::filter(int root, bool favorites, std::string query, Order order, FolderScope scope) {
    trim(query);
    std::replace(query.begin(), query.end(), '\\', '/');
    worker_->post({Op::Filter, std::move(query), root, favorites, 0, order, std::move(scope)});
}
} // namespace sprig
