#pragma once

#include "config.h"
#include "image_buffer.h"
#include "metadata_stripper.h"

#include <cstdint>
#include <string>

namespace qqss {

struct PurifyOptions {
    bool strip_metadata = true;
    bool remove_watermark = true;
    WatermarkLevel level = WatermarkLevel::Standard;
    bool allow_micro_crop = true;
};

struct PurifyStats {
    int orig_width = 0;
    int orig_height = 0;
    int final_width = 0;
    int final_height = 0;
    bool alpha_flattened = false;
    size_t flat_pixels_median_filtered = 0;
    size_t edge_pixels_bilateral_filtered = 0;
    bool frequency_scrubbed = false;
    bool geometry_desynced = false;
    bool jpeg_requantized = false;
    bool lsb_scrubbed = false;
};

struct StegoIndicators {
    bool suspicious_alpha_stego = false;
    size_t near_opaque_alpha_pixels = 0;
    double lsb_bit0_entropy = 0.0;
    double lsb_flat_flip_ratio = 0.0;
    bool suspicious_lsb = false;
};

struct PurifyResult {
    bool success = false;
    std::string error;
    std::string format;
    MetadataReport metadata;
    PurifyStats stats;
    size_t input_bytes = 0;
    size_t output_bytes = 0;
    uint64_t output_hash = 0;        // FNV-1a of the bytes written (lets watchers recognise their own output)
    std::string output_format;       // container actually written: PNG / JPEG / BMP / TIFF / WEBP
    bool watermark_skipped = false;  // pixels left untouched (format cannot be re-encoded, e.g. WebP)
};

bool purify_image(ImageBuffer& img, const PurifyOptions& opts, PurifyStats* stats = nullptr);

bool purify_file(const std::wstring& input_path,
                 const std::wstring& output_path,
                 const PrivacyConfig& cfg,
                 PurifyResult& result);

StegoIndicators analyze_stego_indicators(const ImageBuffer& img);

} // namespace qqss
