// SPDX-License-Identifier: MIT
#include "profile.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace sprig {
namespace fs = std::filesystem;

void Preferences::setTile(int size) {
    tile = std::clamp(size, tileMin, tileMax);
}

AlbumPosition& Preferences::position(int root, bool favorites) {
    const int sort = (order.key==SortKey::Name ? 2 : 0) + int(order.ascending);
    return positions[{favorites ? -1 : root, sort}];
}

void Preferences::forgetAlbum(int root) {
    if (root > 0) positions.erase(positions.lower_bound({root,0}), positions.upper_bound({root,3}));
}

bool Preferences::load(const fs::path& folder) {
    std::ifstream in(folder/"settings.ini");
    Preferences next;
    int size;
    bool name;
    if (!(in >> size >> next.grouped >> next.timeline >> next.collapsed >> next.railWidth
             >> next.dark >> next.showNames >> name >> next.order.ascending)) return false;
    next.setTile(size);
    next.railWidth = std::clamp(next.railWidth, railMin, railMax);
    next.order.key = name ? SortKey::Name : SortKey::Modified;
    // A damaged trailing position must not make the display settings unreadable.
    std::string line;
    while (std::getline(in,line)) {
        std::istringstream row(line);
        if (line.compare(0,12,"sidebarTree ")==0) {
            std::string key;
            bool enabled;
            if (row >> key >> enabled) next.sidebarTree = enabled;
            continue;
        }
        if (line.compare(0,6,"audio ")==0) {
            std::string key;
            int level;
            bool mute;
            if (row >> key >> level >> mute) {
                next.volume=std::clamp(level,0,100);
                next.muted=mute;
            }
            continue;
        }
        int album, sort;
        AlbumPosition p;
        if (row >> album >> sort >> p.index >> p.pathKey >> p.offset) {
            if (album>=-1 && sort>=0 && sort<4 && p.offset>=-1 && p.offset<=1 &&
                (p.index>=0 || (p.index==-1 && p.offset>0))) next.positions[{album,sort}] = p;
        }
    }
    *this = std::move(next);
    return true;
}

bool Preferences::save(const fs::path& folder) const {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) return false;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto temp = folder/("settings.ini.tmp-"+std::to_string(stamp));
    std::ofstream out(temp);
    out << tile << ' ' << grouped << ' ' << timeline << ' ' << collapsed << ' ' << railWidth << '\n'
        << dark << ' ' << showNames << ' ' << (order.key==SortKey::Name) << ' ' << order.ascending << '\n';
    out << "sidebarTree " << sidebarTree << '\n';
    out << "audio " << volume << ' ' << muted << '\n';
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const auto& [key,p] : positions) {
        if (p.index < 0 && p.offset <= 0) continue;
        out << key.first << ' ' << key.second << ' ' << p.index << ' ' << p.pathKey << ' ' << p.offset << '\n';
    }
    out.close();
    if (out) {
        const auto dest = folder/"settings.ini";
        fs::rename(temp, dest, ec);
        // Windows may briefly deny replacement between consecutive saves.
        if (ec == std::errc::permission_denied || ec == std::errc::device_or_resource_busy)
            fs::rename(temp, dest, ec);
        if (!ec) return true;
    }
    fs::remove(temp,ec);
    return false;
}

std::string createProfileDirectory(const fs::path& executableDir) {
    if (!executableDir.is_absolute()) return {};
    const auto folder = executableDir/"SprigData";
    std::error_code ec;
    fs::create_directories(folder,ec);
    if (ec) return {};
    return folder.u8string();
}
} // namespace sprig
