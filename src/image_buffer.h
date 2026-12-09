#pragma once

#include <cstdint>
#include <vector>

namespace qqss {

// FNV-1a 64-bit over a byte range (used for content identity, not for security).
inline uint64_t fnv1a64(const uint8_t* data, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

struct ImageBuffer {
    int width = 0;
    int height = 0;
    bool has_alpha = false;
    // Always width * height * 4 bytes in RGBA order.
    std::vector<uint8_t> pixels;

    bool empty() const {
        return width <= 0 || height <= 0 ||
               pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    }

    size_t pixel_count() const {
        return static_cast<size_t>(width) * static_cast<size_t>(height);
    }

    // FNV-1a 64-bit hash over dimensions, alpha flag, and RGBA pixels.
    uint64_t content_hash() const {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&h](uint64_t v) {
            for (int i = 0; i < 8; ++i) {
                h ^= static_cast<uint8_t>((v >> (i * 8)) & 0xFF);
                h *= 1099511628211ULL;
            }
        };
        mix(static_cast<uint64_t>(width));
        mix(static_cast<uint64_t>(height));
        mix(static_cast<uint64_t>(has_alpha ? 1 : 0));
        for (uint8_t b : pixels) {
            h ^= b;
            h *= 1099511628211ULL;
        }
        return h;
    }
};

} // namespace qqss
