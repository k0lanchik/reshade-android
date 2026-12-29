#include "core/image.hpp"

#include "core/log.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO 1
#include "stb_image.h"

#include <cstdio>

namespace ra {

bool load_image_rgba(const std::string &path, ImageRgba &out) {
    out = ImageRgba();
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        RA_LOGW("image not found: %s", path.c_str());
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(f);
        return false;
    }
    std::vector<unsigned char> bytes(static_cast<size_t>(size));
    size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) return false;

    int w = 0, h = 0, comp = 0;
    stbi_uc *data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (!data) {
        RA_LOGW("failed to decode image %s: %s", path.c_str(), stbi_failure_reason());
        return false;
    }
    out.width = w;
    out.height = h;
    out.pixels.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(data);
    RA_LOGI("loaded texture %s (%dx%d, %d channels)", path.c_str(), w, h, comp);
    return true;
}

} // namespace ra
