// SPDX-License-Identifier: MIT
#pragma once
#include "profile.hpp"
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sprig {

struct Photo {
    std::string path, name, day; // UTF-8, native separators, local YYYY-MM-DD
    std::int64_t modified = 0;  // Unix milliseconds
    std::uint64_t bytes = 0;
    bool favorite = false;
    int root = 0;

    // Stable across runs without copying file names into the settings file.
    std::uint64_t pathKey() const {
        std::uint64_t n = 14695981039346656037ull;
        for (unsigned char c : path) n = (n^c)*1099511628211ull;
        return n;
    }
};

enum class Subfolders { Include, Ignore, Separate };

struct Folder {
    int id = 0;
    std::string path, name; // name is the album's display name
    bool offline = false, recursive = true;
    std::string folderName() const;
    bool hasAlbumBelow(const std::vector<Folder>& folders) const;
};

// All public methods run on the UI thread. wake() only signals the event loop
// from the worker. poll() applies the newest snapshot and returns true on change.
class Library {
public:
    explicit Library(std::string profile, std::function<void()> wake = {},
                     std::shared_ptr<const LegacyAlbum> legacy = {});
    ~Library();
    bool poll();
    // Inspect a batch on the index thread. Leaf folders are added directly.
    void inspect(std::vector<std::string> paths);
    std::deque<std::vector<std::string>> choices;
    void add(std::string path, Subfolders mode = Subfolders::Include);
    void addBatch(std::vector<std::string> paths, Subfolders mode);
    void setRecursive(int id, bool recursive);
    void setAlbumName(int id, std::string name); // empty restores the folder name
    void remove(int id); // index only
    void refresh(int id = 0);
    void pause(bool hold);
    void favorite(std::string path); // toggle
    void filter(int root, bool favorites, std::string query, Order order = {});

    const std::vector<Photo>& photos() const { return *visible_; }
    std::shared_ptr<const std::vector<Photo>> snapshot() const { return visible_; }
    const std::vector<Folder>& folders() const { return folders_; }
    bool ready = false, busy = false, paused = false, discovering = false;
    int scanned = 0;
    std::string message; // notification for this poll only
    int added = 0;       // added or already indexed root ID for this poll only
    std::uint64_t revision = 0; // changes only when photos() changes

private:
    using Photos = std::vector<Photo>;
    std::shared_ptr<const Photos> visible_ = std::make_shared<Photos>();
    std::vector<Folder> folders_;
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace sprig
