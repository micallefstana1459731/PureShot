#pragma once

#include "image_buffer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qqss {

class GdiplusScope {
public:
    GdiplusScope();
    ~GdiplusScope();
    GdiplusScope(const GdiplusScope&) = delete;
    GdiplusScope& operator=(const GdiplusScope&) = delete;
    bool ok() const { return ok_; }

private:
    ULONG_PTR token_ = 0;
    bool ok_ = false;
};

// Decodes with embedded colour management (ICC / gAMA / cHRM) applied, so pixels come out in sRGB and the
// profile can be dropped safely. Falls back to a plain decode if the embedded profile is unusable.
bool decode_image_bytes(const std::vector<uint8_t>& bytes, ImageBuffer& out, std::string* detected_format = nullptr);
bool encode_png_bytes(const ImageBuffer& img, std::vector<uint8_t>& out, bool strip_meta = true);
bool encode_jpeg_bytes(const ImageBuffer& img, int quality, std::vector<uint8_t>& out, bool strip_meta = true);
bool encode_bmp_bytes(const ImageBuffer& img, std::vector<uint8_t>& out);
// Lossless LZW TIFF via GDI+ (no EXIF/XMP/IPTC is written for a freshly constructed bitmap).
bool encode_tiff_bytes(const ImageBuffer& img, std::vector<uint8_t>& out);

bool dib_to_image_buffer(const void* dib_ptr, size_t dib_size, ImageBuffer& out);
HGLOBAL image_buffer_to_dib_hglobal(const ImageBuffer& img);

} // namespace qqss
