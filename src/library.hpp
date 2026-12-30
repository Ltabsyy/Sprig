// SPDX-License-Identifier: MIT
#pragma once
#include "profile.hpp"
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sprig {

struct Photo {
    std::string path, name, day; // UTF-8, native separators, local YYYY-MM-DD
    std::int64_t modified = 0;  // Unix milliseconds
    std::uint64_t bytes = 0;
    int root = 0;

    // Stable across runs without copying file names into the settings file.
    std::uint64_t pathKey() const {
        std::uint64_t n = 14695981039346656037ull;
        for (unsigned char c : path) n = (n^c)*1099511628211ull;
        return n;
    }
};

// Existing collection policies in library.sqlite. New albums always use Tree.
enum class Subfolders { Include, Ignore, Tree };

struct Folder {
    int id = 0;
    std::string path, name, defaultName;
    Subfolders mode = Subfolders::Tree;
    int depth = 0;
    int parent = 0, source = 0; // source owns the only scanner for this tree
    int direct = 0, total = 0, descendants = 0;
    int hidden = 0; // out-of-scope links kept when a merged album becomes local
    int indexed = 0, nodes = 1; // counts include excluded branches for removal
    int scope = 0; // local (0) or subtree (1)
    std::shared_ptr<const Photo> cover; // newest visible photo in this branch
    bool offline = false, collapsed = true, excluded = false;
    std::uint64_t exclusionRevision = 0; // Last change under this top-level source.
    bool aggregate() const {
        return mode == Subfolders::Tree ? scope != 0 : mode == Subfolders::Include;
    }
    std::string folderName() const;
};

// All public methods run on the UI thread. wake() only signals the event loop
// from the worker. poll() applies the newest snapshot and returns true on change.
class Library {
public:
    explicit Library(const std::string& profile, std::function<void()> wake = {});
    ~Library();
    bool poll();
    void add(std::string path);
    void addBatch(std::vector<std::string> paths);
    void setScope(int id, bool includeChildren);
    void collapse(int id, bool collapsed);
    void reveal(int id);
    void exclude(int id, bool excluded);
    void excludeChildren(int parent);
    void restoreAll(int source);
    void setAlbumName(int id, std::string name); // empty restores the folder name
    void remove(int id); // index only
    void refresh(int id = 0);
    void pause(bool hold);
    // Membership is shared by the grid and every open navigation snapshot.
    bool isFavorite(const std::string& path) const;
    void favorite(const std::string& path);
    void filter(int root, bool favorites, std::string query, Order order = {});
    struct View {
        int album;
        bool favorites, aggregate;
        std::string query;
        Order order;
    };
    using PhotoList = std::shared_ptr<const std::vector<Photo>>;
    using ReceiveList = std::function<void(PhotoList)>;
    // Rebuild an open tab's original selection without changing the grid.
    void refreshGallery(View view, ReceiveList receive);

    const std::vector<Photo>& photos() const { return *visible_; }
    std::shared_ptr<const std::vector<Photo>> snapshot() const { return visible_; }
    // Preorder includes folded descendants. The sidebar only needs visible rows.
    const std::vector<Folder>& folders() const { return tree_->albums; }
    const std::vector<Folder>& exclusions() const { return tree_->exclusions; }
    const std::vector<std::size_t>& sidebar() const { return tree_->sidebar; }
    const std::vector<std::size_t>& roots() const { return tree_->roots; }
    const std::vector<int>& children(int id) const;
    struct Card {
        int id = 0, count = 0;
        std::shared_ptr<const Photo> cover;
    };
    const std::vector<Card>& cards() const { return *cards_; }
    const Folder* folder(int id) const;
    int topLevel(const std::string& path) const;
    bool inBranch(int id, int ancestor) const;
    bool ready = false, busy = false, paused = false;
    int scanned = 0;
    std::string message; // notification for this poll only
    int added = 0;       // added or already indexed root ID for this poll only
    std::vector<int> forgotten; // drop scroll positions only for deleted nodes
    std::uint64_t treeRevision = 0, exclusionRevision = 0;
    std::uint64_t revision = 0; // new rows or completion of a requested filter

private:
    using Favorites = std::unordered_set<std::string>;
    Favorites favorites_;
    std::deque<std::string> pendingFavorites_;
    using Photos = std::vector<Photo>;
    std::uint64_t appliedFilter_ = 0;
    std::shared_ptr<const Photos> visible_ = std::make_shared<Photos>();
    using Cards = std::vector<Card>;
    std::shared_ptr<const Cards> cards_ = std::make_shared<Cards>();
    struct Tree {
        std::vector<Folder> albums, exclusions;
        std::vector<std::size_t> sidebar, roots;
        std::unordered_map<int,std::vector<int>> children;
        std::unordered_map<int,std::size_t> index;
    };
    std::shared_ptr<const Tree> tree_ = std::make_shared<Tree>();
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace sprig
