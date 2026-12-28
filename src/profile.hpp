// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sprig {
enum class SortKey { Modified, Name };
struct Order {
    SortKey key = SortKey::Modified;
    bool ascending = false;
};

struct AlbumPosition {
    int index = -1; // -1 keeps the top pinned even when new photos arrive.
    std::uint64_t pathKey = 0;
    float offset = 0; // Fraction of a tile row, negative in its heading or gap.
};

struct Preferences {
    static constexpr int railMin = 196, railDefault = 240, railMax = 340;
    int railWidth = railDefault;
    int tile = 198;
    bool grouped = true, timeline = true, collapsed = false;
    bool dark = false, showNames = false;
    Order order;
    AlbumPosition& position(int root, bool favorites);
    void forgetAlbum(int root);
    bool load(const std::filesystem::path& folder);
    bool save(const std::filesystem::path& folder) const;
private:
    // Folder ids are positive. Reserve 0 for all photos and -1 for favorites.
    std::map<std::pair<int,int>,AlbumPosition> positions;
};

struct LegacyAlbum {
    Preferences prefs;
    std::vector<std::string> roots, favorites;
};

struct Profile {
    std::string folder;
    std::shared_ptr<const LegacyAlbum> legacy;
};
// An empty result means no usable executable-relative directory.
Profile chooseProfile(const std::filesystem::path& executableDir);
} // namespace sprig
