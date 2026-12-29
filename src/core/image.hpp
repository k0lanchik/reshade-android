#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ra {

struct ImageRgba {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; // width * height * 4, RGBA8
    bool valid() const { return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4; }
};

bool load_image_rgba(const std::string &path, ImageRgba &out);

} // namespace ra
