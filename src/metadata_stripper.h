#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qqss {

struct MetadataReport {
    std::string format = "UNKNOWN";
    std::vector<std::string> stripped_items;
    std::vector<std::string> kept_color_items; // colour-only data deliberately retained (keep_color=true)
    size_t bytes_before = 0;
    size_t bytes_after = 0;
    size_t metadata_bytes_removed = 0;
    size_t trailing_bytes_removed = 0;

    bool had_metadata() const {
        return !stripped_items.empty() || metadata_bytes_removed > 0 || trailing_bytes_removed > 0;
    }
};

std::string detect_image_format(const std::vector<uint8_t>& bytes);

// keep_color=true retains colour-interpretation data only (PNG sRGB/gAMA/cHRM/cICP/iCCP, JPEG APP2 ICC_PROFILE,
// WebP ICCP) so wide-gamut images keep their colours in lossless metadata-only mode. Everything else that is not
// required to decode the pixels is removed (whitelist approach for every container).
bool strip_png_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report = nullptr,
                        bool keep_color = false);
bool strip_jpeg_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report = nullptr,
                         bool keep_color = false);
bool strip_bmp_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report = nullptr);
bool strip_webp_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report = nullptr,
                         bool keep_color = false);

bool strip_metadata_auto(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report = nullptr,
                         bool keep_color = false);
MetadataReport inspect_image_metadata(const std::vector<uint8_t>& in, bool keep_color = false);

} // namespace qqss
