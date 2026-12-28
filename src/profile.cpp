// SPDX-License-Identifier: MIT
#include "profile.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <limits>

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
    std::ifstream in(folder/"settings.ini");
    Preferences next;
    bool name;
    if (!(in >> next.tile >> next.grouped >> next.timeline >> next.collapsed >> next.railWidth
             >> next.dark >> next.showNames >> name >> next.order.ascending)) return false;
    next.tile = std::clamp(next.tile, 32, 384);
    next.railWidth = std::clamp(next.railWidth, railMin, railMax);
    next.order.key = name ? SortKey::Name : SortKey::Modified;
    // A damaged trailing position must not make the display settings unreadable.
    int album, sort;
    AlbumPosition p;
    while (in >> album >> sort >> p.index >> p.pathKey >> p.offset) {
        if (album>=-1 && sort>=0 && sort<4 && p.index>=0 && p.offset>=-1 && p.offset<=1)
            next.positions[{album,sort}] = p;
    }
    *this = next;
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
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const auto& [key,p] : positions) {
        if (p.index < 0) continue;
        out << key.first << ' ' << key.second << ' ' << p.index << ' ' << p.pathKey << ' ' << p.offset << '\n';
    }
    out.close();
    if (out) {
        fs::rename(temp, folder/"settings.ini", ec);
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
    if (!fs::exists(folder/"library.sqlite",ec) && !ec &&
        !fs::exists(folder/"settings.ini",ec) && !ec)
        result.legacy=readCache(folder/"zhitou.cache");
    return result;
}
} // namespace sprig
