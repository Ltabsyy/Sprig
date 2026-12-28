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
#include <mutex>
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
    fs::directory_iterator current;
    std::unordered_map<std::string, FileStamp> previous;
    bool incomplete = false, first = true;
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
bool nameLess(const Photo& a, const Photo& b) {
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

enum class Op { Add, SetAlbumName, Remove, Refresh, Pause, Favorite, Filter };
struct Request {
    Op op;
    std::string value;
    int id = 0;
    bool flag = false;
    std::uint64_t serial = 0;
    Order order;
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
    Request filter{Op::Filter, {}};
    bool paused = false, dirty = true;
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
    void publish(std::string notice = {}, int added = 0) {
        {
            std::lock_guard lock(mutex);
            if (!pending) pending = std::make_unique<Snapshot>();
            pending->rows = visible;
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
             "CREATE TABLE IF NOT EXISTS photos(path TEXT PRIMARY KEY,root INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,"
             "modified INTEGER NOT NULL,bytes INTEGER NOT NULL,day TEXT NOT NULL,favorite INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS by_root ON photos(root);"
             "CREATE INDEX IF NOT EXISTS by_modified ON photos(modified DESC,path)");
        if (legacy) { importPrevious(); legacy.reset(); }
        Statement roots(db, "SELECT id,path,name FROM roots LEFT JOIN album_names ON root=id ORDER BY id");
        while (roots.next()) addRoot(int(roots.number(0)), roots.text(1), roots.text(2));
        reload();
        publish();
    }
    void reload() {
        if (!dirty || filter.serial != requestedFilter) return;
        std::string sql = "SELECT path,day,modified,bytes,favorite,root FROM photos "
            "WHERE (?1=0 OR root=?1) AND (?2=0 OR favorite=1) AND "
            "(?3='' OR instr(day,?3)>0 OR instr(lower(replace(path,'\\','/')),lower(?3))>0 "
            "OR root IN (SELECT root FROM album_names WHERE instr(lower(replace(name,'\\','/')),lower(?3))>0)) ";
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
            std::sort(rows->begin(), rows->end(), nameLess);
            if (!order.ascending) std::reverse(rows->begin(), rows->end());
        }
        if (filter.serial != requestedFilter) return;
        visible = std::move(rows);
        dirty = false;
    }
    void schedule(int id) {
        if (std::find(queued.begin(), queued.end(), id) == queued.end()) queued.push_back(id);
    }
    void addRoot(int id, const std::string& path, const std::string& name = {}) {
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
    void add(const std::string& path) {
        Error ec;
        auto root = fs::canonical(fs::u8path(path), ec);
        if (ec || !fs::is_directory(root, ec)) return publish("文件夹不可访问，请检查权限或连接。");
        if (contains(profile, root))
            return publish("不能将枝头的数据目录添加到相册。");
        for (const auto& f : folders) {
            const auto other = fs::u8path(f.path);
            if (contains(other, root)) return publish("已在索引范围内 · " + f.name, f.id);
            if (contains(root, other)) return publish("请先从相册移除重叠的子文件夹。");
        }
        Statement q(db, "INSERT INTO roots(path) VALUES(?)");
        q.bind(1, root.u8string());
        q.next();
        const int id = int(sqlite3_last_insert_rowid(db));
        addRoot(id, root.u8string());
        publish({}, id);
    }
    void handle(Request cmd) {
        switch (cmd.op) {
        case Op::Add:
            return add(cmd.value);
        case Op::SetAlbumName:
            setAlbumName(cmd.id, cmd.value);
            break;
        case Op::Remove: {
            Statement q(db, "DELETE FROM roots WHERE id=?");
            q.bind(1, cmd.id);
            q.next();
            if (scan && scan->id == cmd.id) scan.reset();
            watches.erase(cmd.id);
            queued.erase(std::remove(queued.begin(), queued.end(), cmd.id), queued.end());
            folders.erase(std::remove_if(folders.begin(), folders.end(),
                [&](const auto& f){ return f.id == cmd.id; }), folders.end());
            if (filter.id == cmd.id) filter.id = 0;
            dirty = true;
            break;
        }
        case Op::Refresh:
            for (const auto& f : folders) if (!cmd.id || cmd.id == f.id) schedule(f.id);
            break;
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
        reload();
        publish();
    }
    void begin() {
        scan = std::make_unique<Scan>();
        auto& s = *scan;
        s.id = queued.front();
        SPRIG_LOG("scan.begin id=%d",s.id);
        queued.pop_front();
        for (const auto& f : folders) if (f.id == s.id) s.root = fs::u8path(f.path);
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
            dirty = true;
        }
        const bool incomplete = s.incomplete;
        SPRIG_LOG("scan.end id=%d files=%d online=%d incomplete=%d",s.id,s.scanned,int(online),int(incomplete));
        scan.reset();
        reload();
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
                if (!contains(profile, path))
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
            dirty = true;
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
            SPRIG_LOG("index.open.begin");
            open();
            SPRIG_LOG("index.open.end albums=%zu",folders.size());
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
            SPRIG_LOG("index.error sqlite=%d",db?sqlite3_extended_errcode(db):-1);
            scan.reset();
            queued.clear();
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
void Library::refresh(int id) { worker_->post({Op::Refresh, {}, id}); }
void Library::pause(bool hold) { worker_->post({Op::Pause, {}, 0, hold}); }
void Library::favorite(std::string path) { worker_->post({Op::Favorite, std::move(path)}); }
void Library::filter(int root, bool favorites, std::string query, Order order) {
    trim(query);
    std::replace(query.begin(), query.end(), '\\', '/');
    worker_->post({Op::Filter, std::move(query), root, favorites, 0, order});
}
} // namespace sprig
