// SPDX-License-Identifier: MIT
#pragma once
#include "formats.hpp"
#include "library.hpp"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace sprig::indexing {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Error = std::error_code;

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

inline bool contains(const fs::path& parent, const fs::path& child) {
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

inline bool supported(const fs::path& file) {
    const auto ext = imageExtension(file);
    return std::find(imageExtensions.begin(), imageExtensions.end(), ext) != imageExtensions.end();
}

struct FileStamp {
    std::int64_t ms, bytes;
    int owner = 0;
};

// Use OS timestamps to avoid rounding each file through two calls to now()
// (C++17 has no portable filesystem-clock to system-clock conversion).
enum class Kind { Skip, Failed, Directory, Image };

inline Kind classify(const fs::path& path, FileStamp& stamp) {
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

inline std::string localDay(std::int64_t ms) {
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
    Watch() = default;
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    std::vector<std::pair<fs::path, fs::file_time_type>> directories;
#ifdef _WIN32
    HANDLE changes = INVALID_HANDLE_VALUE;
    ~Watch() { if (changes != INVALID_HANDLE_VALUE) FindCloseChangeNotification(changes); }
#endif
    void start(const fs::path& root, const fs::path& profile, bool recursive) {
#ifdef _WIN32
        if (!contains(root, profile))
            changes = FindFirstChangeNotificationW(root.c_str(), recursive,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
#endif
    }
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

// The worker commits one bounded batch at a time. At the end, previous
// contains only the missing files, unless an unreadable directory interrupted us.
struct Scan {
    using Batch = std::vector<std::pair<std::string, FileStamp>>;
    int id, scanned = 0;
    fs::path root;
    Subfolders mode;
    std::unordered_map<std::string, FileStamp> previous;
    bool incomplete = false;

    explicit Scan(const Folder& f) : id(f.id), root(fs::u8path(f.path)), mode(f.mode), dirs{root} {}
    bool finished() const { return dirs.empty() && current == fs::directory_iterator{}; }

    template<class Excluded>
    Batch next(const fs::path& profile, Watch& watch, Excluded excluded) {
        const auto start = Clock::now();
        Batch changes;
        for (int n = 0; n < (first ? 96 : 1024) && Clock::now()-start < std::chrono::milliseconds(30); ++n) {
            Error ec;
            if (current == fs::directory_iterator{}) {
                if (dirs.empty()) break;
                auto dir = std::move(dirs.back());
                dirs.pop_back();
                watch.add(dir);
                current = fs::directory_iterator(dir, ec);
                if (ec) incomplete = true;
                continue;
            }
            auto path = current->path();
            current.increment(ec);
            if (ec) incomplete = true;
            FileStamp file{};
            switch (classify(path, file)) {
            case Kind::Failed: incomplete = true; break;
            case Kind::Skip: break;
            case Kind::Directory:
                if (mode != Subfolders::Ignore && !contains(profile, path) && !excluded(path))
                    dirs.push_back(std::move(path));
                break;
            case Kind::Image: {
                ++scanned;
                auto key = path.u8string();
                auto it = previous.find(key);
                if (it != previous.end()) file.owner = it->second.owner;
                if (it == previous.end() || it->second.ms != file.ms || it->second.bytes != file.bytes)
                    changes.emplace_back(std::move(key), file);
                if (it != previous.end()) previous.erase(it);
                break;
            }
            }
        }
        first = false;
        return changes;
    }
private:
    std::vector<fs::path> dirs;
    fs::directory_iterator current;
    bool first = true;
};
} // namespace sprig::indexing
