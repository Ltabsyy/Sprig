// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <string_view>
#include <filesystem>
#include <string>

namespace sprig {
// The album scanner and the system file picker offer the same formats.
inline constexpr std::array imageExtensions{
    "jpg", "jpeg", "jpe", "jfif", "png", "bmp", "gif", "webp", "svg",
    "tif", "tiff", "heic", "heif", "avif"
};

inline constexpr std::array videoExtensions{
    "mp4", "m4v", "mov", "3gp", "3g2", "mkv", "webm", "avi", "ts", "mts", "m2ts", "flv", "f4v"
};
inline bool isVideo(std::string_view name){
    const auto dot=name.rfind('.');
    if(dot==name.npos) return false;
    name.remove_prefix(dot+1);
    if(name.size()>4) return false;
    char ext[5]{};
    for(size_t i=0;i<name.size();++i){
        const char c=name[i];
        ext[i]=c>='A' && c<='Z'?char(c+'a'-'A'):c;
    }
    return std::find(videoExtensions.begin(),videoExtensions.end(),std::string_view(ext))!=videoExtensions.end();
}

inline std::string imageExtension(const std::filesystem::path& path) {
    auto ext = path.extension().u8string();
    ext.erase(0, 1);
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return ext;
}
} // namespace sprig
