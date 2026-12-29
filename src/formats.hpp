// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <filesystem>
#include <string>

namespace sprig {
// The album scanner and the system file picker offer the same formats.
inline constexpr std::array imageExtensions{
    "jpg", "jpeg", "jpe", "jfif", "png", "bmp", "gif", "webp", "svg",
    "tif", "tiff", "heic", "heif", "avif"
};

inline std::string imageExtension(const std::filesystem::path& path) {
    auto ext = path.extension().u8string();
    ext.erase(0, 1);
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return ext;
}
} // namespace sprig
