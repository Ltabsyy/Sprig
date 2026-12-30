// SPDX-License-Identifier: MIT
#pragma once
#include "profile.hpp"
#include <cstdint>
#include <functional>
#include <map>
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

struct Folder {
    int id = 0;
    std::string path, name; // name is the album's display name
    bool offline = false;
    bool hasChildren = false; // Visible child folders, while sidebar trees are enabled.
    std::string folderName() const;
};

// Relative paths use '/' within an album. The empty path denotes its root.
struct FolderScope {
    std::string path;
    bool directOnly = false;
    bool active() const { return directOnly || !path.empty(); }
};
struct AlbumFolder {
    int direct = 0, total = 0;
    Photo cover;
    std::vector<std::string> children;
};
using AlbumFolders = std::map<std::string, AlbumFolder>;

// All public methods run on the UI thread. wake() only signals the event loop
// from the worker. poll() applies the newest snapshot and returns true on change.
class Library {
public:
    explicit Library(std::string profile, std::function<void()> wake = {},
                     std::shared_ptr<const LegacyAlbum> legacy = {});
    ~Library();
    bool poll();
    void add(std::string path);
    void setAlbumName(int id, std::string name); // empty restores the folder name
    // Rules use album-relative paths separated by '/'. Siblings includes the
    // selected folder. Restoring an empty path clears this album's rules.
    void exclude(int album, std::string relative, bool siblings = false);
    void restore(int album, std::string relative);
    const std::vector<std::string>& excluded(int album) const;
    // A specific album applies only its own rules. Album 0 combines all
    // albums and hides a photo only if every album containing it does.
    bool isExcluded(const std::string& absolute, int album = 0) const;
    void remove(int id); // index only
    void refresh(int id = 0);
    void pause(bool hold);
    void favorite(std::string path); // toggle
    void filter(int root, bool favorites, std::string query, Order order = {}, FolderScope scope = {});
    // Unopened albums only need to know whether to show a disclosure button.
    void trackBranches(bool enabled);
    // Selected and expanded albums retain unfiltered directory snapshots.
    // A tree is null before the first result and after unsubscribing.
    void showTree(int root, bool show);
    std::shared_ptr<const AlbumFolders> tree(int root) const;

    const std::vector<Photo>& photos() const { return *visible_; }
    std::shared_ptr<const std::vector<Photo>> snapshot() const { return visible_; }
    const std::vector<Folder>& folders() const { return folders_; }
    const AlbumFolders& directories() const { return *directories_; }
    bool ready = false, busy = false, paused = false;
    int scanned = 0;
    std::string message; // notification for this poll only
    int added = 0;       // added or already indexed root ID for this poll only
    std::uint64_t revision = 0; // changes only when photos() changes
    std::uint64_t exclusionRevision = 0;

private:
    using Photos = std::vector<Photo>;
    using Trees = std::map<int, std::shared_ptr<const AlbumFolders>>;
    struct Exclusions;
    std::shared_ptr<const Exclusions> exclusions_;
    Trees trees_;
    std::shared_ptr<const Photos> visible_ = std::make_shared<Photos>();
    std::shared_ptr<const AlbumFolders> directories_ = std::make_shared<AlbumFolders>();
    std::vector<Folder> folders_;
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace sprig
