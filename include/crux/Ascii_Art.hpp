#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace crux {

struct BannerArt {
    std::vector<std::string> lines;
    std::size_t width = 0;  // Display column width (UTF-8 code point count)
    std::size_t height = 0;
};

BannerArt render_3d_banner(std::string_view text);

} // namespace crux
