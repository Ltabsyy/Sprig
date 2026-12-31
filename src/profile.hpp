// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace sprig {
enum class SortKey { Modified, Name };
struct Order {
    SortKey key = SortKey::Modified;
    bool ascending = false;
};

struct AlbumPosition {
    int index = -1; // -1 uses the folder grid fraction. A zero offset pins its top.
    std::uint64_t pathKey = 0;
    float offset = 0; // Fraction of a tile row, negative in its heading or gap.
};

struct Preferences {
    static constexpr int railMin = 196, railDefault = 240, railMax = 340;
    static constexpr int tileMin = 32, tileDefault = 198, tileMax = 384;
    int railWidth = railDefault;
    int tile = tileDefault;
    bool grouped = false, timeline = false, collapsed = false;
    bool dark = false, showNames = false, sidebarTree = false;
    int volume=70;
    bool muted=false;
    Order order;
    void setTile(int size);
    AlbumPosition& position(int root, bool favorites);
    void forgetAlbum(int root);
    bool load(const std::filesystem::path& folder);
    bool save(const std::filesystem::path& folder) const;
private:
    // Folder ids are positive. Reserve 0 for all photos and -1 for favorites.
    std::map<std::pair<int,int>,AlbumPosition> positions;
};

// Return the UTF-8 path of SprigData next to the executable, or empty on failure.
std::string createProfileDirectory(const std::filesystem::path& executableDir);
} // namespace sprig
