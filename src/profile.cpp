// SPDX-License-Identifier: MIT
#include "profile.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>

namespace sprig {
namespace fs = std::filesystem;

AlbumPosition& Preferences::position(int root, bool favorites) {
    const int sort = (order.key==SortKey::Name ? 2 : 0) + int(order.ascending);
    return positions[{favorites ? -1 : root, sort}];
}

void Preferences::forgetAlbum(int root) {
    if (root > 0) positions.erase(positions.lower_bound({root,0}), positions.upper_bound({root,3}));
}

bool Preferences::load(const fs::path& folder) {
    std::ifstream in(folder/"neo.ini");
    Preferences next;
    if (!(in >> next.tile >> next.grouped >> next.timeline >> next.collapsed)) return false;
    next.tile = std::clamp(next.tile, 32, 384);
    // The original Sprig preferences contained just these first four values.
    in >> std::ws;
    if (!in.eof()) {
        bool name;
        if (!(in >> next.dark >> next.showNames >> name >> next.order.ascending)) return false;
        next.order.key = name ? SortKey::Name : SortKey::Modified;
        // Parse each trailing record independently so a damaged position
        // cannot hide a later preference.
        for (std::string line; std::getline(in, line);) {
            std::istringstream row(line);
            if (row.peek() == 's') {
                std::string key;
                bool enabled;
                if (row >> key >> enabled && key == "sidebarTree") next.sidebarTree = enabled;
                continue;
            }
            int album, sort;
            AlbumPosition p;
            if (row >> album >> sort >> p.index >> p.pathKey >> p.offset &&
                album>=-1 && sort>=0 && sort<4 && p.index>=0 && p.offset>=-1 && p.offset<=1)
                next.positions[{album,sort}] = p;
        }
    }
    *this = next;
    return true;
}

bool Preferences::save(const fs::path& folder) const {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) return false;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto temp = folder/("neo.ini.tmp-"+std::to_string(stamp));
    std::ofstream out(temp);
    out << tile << ' ' << grouped << ' ' << timeline << ' ' << collapsed << '\n'
        << dark << ' ' << showNames << ' ' << (order.key==SortKey::Name) << ' ' << order.ascending << '\n';
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const auto& [key,p] : positions) {
        if (p.index < 0) continue;
        out << key.first << ' ' << key.second << ' ' << p.index << ' ' << p.pathKey << ' ' << p.offset << '\n';
    }
    // Keep numeric positions first for readers that predate named options.
    out << "sidebarTree " << sidebarTree << '\n';
    out.close();
    if (out) {
        fs::rename(temp, folder/"neo.ini", ec);
        if (!ec) return true;
    }
    fs::remove(temp,ec);
    return false;
}

namespace {
std::shared_ptr<const LegacyAlbum> readCache(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file,ec) || fs::file_size(file,ec)>32*1024*1024 || ec) return {};
    std::ifstream in(file,std::ios::binary);
    auto album = std::make_shared<LegacyAlbum>();
    auto& prefs = album->prefs;
    int order, density;
    std::string tag;
    if (!(in >> tag >> order >> density >> prefs.dark) || tag!="Zhitou-1" ||
        order<0 || order>3 || density<0 || density>2) return {};
    constexpr int sizes[] = {296,212,150};
    prefs.tile = sizes[density];
    prefs.order = {order<2 ? SortKey::Modified : SortKey::Name, order==1 || order==2};
    prefs.showNames = true;
    prefs.grouped = false;
    while (in >> tag) {
        if (tag=="end") {
            in >> std::ws;
            return in.eof() && !in.bad() ? album : nullptr;
        }
        std::string s;
        if (!(in >> std::quoted(s)) || s.empty() || s.find('\0')!=std::string::npos) return {};
        try {
            auto path = fs::u8path(s).lexically_normal().make_preferred();
            if (!path.is_absolute()) return {};
            if (tag=="folder") album->roots.push_back(path.u8string());
            else if (tag=="favorite") album->favorites.push_back(path.u8string());
            else return {};
        } catch (const std::exception&) { return {}; }
    }
    return {};
}
}

Profile chooseProfile(const fs::path& executableDir) {
    if (!executableDir.is_absolute()) return {};
    const auto folder=executableDir/"SprigData";
    std::error_code ec;
    fs::create_directories(folder,ec);
    if (ec) return {};
    Profile result{folder.u8string(),{}};
    // Only import a legacy file explicitly placed inside this portable profile.
    if (!fs::exists(folder/"library-neo.sqlite",ec) && !ec &&
        !fs::exists(folder/"neo.ini",ec) && !ec)
        result.legacy=readCache(folder/"zhitou.cache");
    return result;
}
} // namespace sprig
