#include "metadata_stripper.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace qqss {

namespace {

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t read_le32_signed(const uint8_t* p) {
    uint32_t u = read_le32(p);
    int32_t s = 0;
    std::memcpy(&s, &u, sizeof(s));
    return s;
}

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

void append_bytes(std::vector<uint8_t>& out, const uint8_t* data, size_t n) {
    out.insert(out.end(), data, data + n);
}

bool is_png_critical_or_transparency(const char type[4]) {
    return std::memcmp(type, "IHDR", 4) == 0 ||
           std::memcmp(type, "PLTE", 4) == 0 ||
           std::memcmp(type, "tRNS", 4) == 0 ||
           std::memcmp(type, "IDAT", 4) == 0 ||
           std::memcmp(type, "IEND", 4) == 0;
}

bool is_png_color_chunk(const char type[4]) {
    return std::memcmp(type, "sRGB", 4) == 0 ||
           std::memcmp(type, "gAMA", 4) == 0 ||
           std::memcmp(type, "cHRM", 4) == 0 ||
           std::memcmp(type, "cICP", 4) == 0 ||
           std::memcmp(type, "iCCP", 4) == 0;
}

// WebP chunks needed to decode still / animated / alpha images.
bool is_webp_image_chunk(const char fourcc[4]) {
    return std::memcmp(fourcc, "VP8 ", 4) == 0 ||
           std::memcmp(fourcc, "VP8L", 4) == 0 ||
           std::memcmp(fourcc, "VP8X", 4) == 0 ||
           std::memcmp(fourcc, "ALPH", 4) == 0 ||
           std::memcmp(fourcc, "ANIM", 4) == 0 ||
           std::memcmp(fourcc, "ANMF", 4) == 0;
}

} // namespace

std::string detect_image_format(const std::vector<uint8_t>& bytes) {
    if (bytes.size() >= 8 &&
        bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E && bytes[3] == 0x47 &&
        bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A) {
        return "PNG";
    }
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xD8) {
        return "JPEG";
    }
    if (bytes.size() >= 2 && bytes[0] == 0x42 && bytes[1] == 0x4D) {
        return "BMP";
    }
    if (bytes.size() >= 12 &&
        std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
        std::memcmp(bytes.data() + 8, "WEBP", 4) == 0) {
        return "WEBP";
    }
    if (bytes.size() >= 6 &&
        (std::memcmp(bytes.data(), "GIF87a", 6) == 0 || std::memcmp(bytes.data(), "GIF89a", 6) == 0)) {
        return "GIF";
    }
    if (bytes.size() >= 4 &&
        ((bytes[0] == 'I' && bytes[1] == 'I' && bytes[2] == 0x2A && bytes[3] == 0x00) ||
         (bytes[0] == 'M' && bytes[1] == 'M' && bytes[2] == 0x00 && bytes[3] == 0x2A))) {
        return "TIFF";
    }
    return "UNKNOWN";
}

bool strip_png_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report,
                        bool keep_color) {
    if (detect_image_format(in) != "PNG") {
        return false;
    }

    MetadataReport rep;
    rep.format = "PNG";
    rep.bytes_before = in.size();

    out.clear();
    out.reserve(in.size());
    append_bytes(out, in.data(), 8);

    size_t pos = 8;
    bool seen_iend = false;
    while (pos + 12 <= in.size()) {
        uint32_t len = read_be32(in.data() + pos);
        uint64_t chunk_total = 12ULL + static_cast<uint64_t>(len);
        if (pos + chunk_total > in.size()) {
            break;
        }
        char type[5]{};
        std::memcpy(type, in.data() + pos + 4, 4);

        if (keep_color && is_png_color_chunk(type)) {
            append_bytes(out, in.data() + pos, static_cast<size_t>(chunk_total));
            rep.kept_color_items.push_back(std::string("PNG:") + type);
            pos += static_cast<size_t>(chunk_total);
        } else if (is_png_critical_or_transparency(type)) {
            append_bytes(out, in.data() + pos, static_cast<size_t>(chunk_total));
            pos += static_cast<size_t>(chunk_total);
            if (std::memcmp(type, "IEND", 4) == 0) {
                seen_iend = true;
                break;
            }
        } else {
            rep.stripped_items.push_back(std::string("PNG:") + type);
            rep.metadata_bytes_removed += static_cast<size_t>(chunk_total);
            pos += static_cast<size_t>(chunk_total);
        }
    }

    if (!seen_iend) {
        return false;
    }

    if (pos < in.size()) {
        size_t trailing = in.size() - pos;
        rep.trailing_bytes_removed = trailing;
        rep.stripped_items.push_back("PNG:EOF_TRAILING");
    }

    rep.bytes_after = out.size();
    if (report) *report = std::move(rep);
    return true;
}

bool strip_jpeg_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report,
                         bool keep_color) {
    if (detect_image_format(in) != "JPEG") {
        return false;
    }

    MetadataReport rep;
    rep.format = "JPEG";
    rep.bytes_before = in.size();

    out.clear();
    out.reserve(in.size());
    out.push_back(0xFF);
    out.push_back(0xD8);

    size_t pos = 2;
    bool seen_eoi = false;

    while (pos < in.size()) {
        // Find next marker (FF prefix, skipping fill bytes)
        if (in[pos] != 0xFF) {
            // Unexpected non-marker bytes before SOS
            return false;
        }
        while (pos < in.size() && in[pos] == 0xFF) {
            ++pos;
        }
        if (pos >= in.size()) {
            break;
        }
        uint8_t marker = in[pos++];

        if (marker == 0x00) {
            continue;
        }
        if (marker == 0xD9) { // EOI
            out.push_back(0xFF);
            out.push_back(0xD9);
            seen_eoi = true;
            break;
        }
        if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            out.push_back(0xFF);
            out.push_back(marker);
            continue;
        }

        if (pos + 2 > in.size()) {
            return false;
        }
        uint16_t seg_len = read_be16(in.data() + pos);
        if (seg_len < 2 || pos + seg_len > in.size()) {
            return false;
        }
        const uint8_t* seg_payload = in.data() + pos + 2;
        size_t payload_len = seg_len - 2;

        if (marker == 0xDA) { // SOS: copy header and scan entropy-coded data
            out.push_back(0xFF);
            out.push_back(marker);
            append_bytes(out, in.data() + pos, seg_len);
            pos += seg_len;

            size_t ecs_start = pos;
            while (pos < in.size()) {
                if (in[pos] == 0xFF) {
                    if (pos + 1 >= in.size()) {
                        ++pos;
                        break;
                    }
                    uint8_t next = in[pos + 1];
                    if (next == 0x00 || (next >= 0xD0 && next <= 0xD7)) {
                        pos += 2;
                        continue;
                    }
                    if (next == 0xFF) {
                        ++pos;
                        continue;
                    }
                    // Found next marker at pos
                    break;
                }
                ++pos;
            }
            append_bytes(out, in.data() + ecs_start, pos - ecs_start);
            continue;
        }

        // APP14 "Adobe" carries the colour transform flag (YCbCr vs YCCK/CMYK): dropping it makes
        // CMYK / YCCK JPEGs decode with wrong colours, and it holds no identifying data.
        if (marker == 0xEE && payload_len >= 12 && std::memcmp(seg_payload, "Adobe", 5) == 0) {
            out.push_back(0xFF);
            out.push_back(marker);
            append_bytes(out, in.data() + pos, seg_len);
            pos += seg_len;
            continue;
        }
        // APP2 ICC_PROFILE: colour interpretation only, optionally retained.
        if (keep_color && marker == 0xE2 && payload_len >= 14 && std::memcmp(seg_payload, "ICC_PROFILE", 12) == 0) {
            out.push_back(0xFF);
            out.push_back(marker);
            append_bytes(out, in.data() + pos, seg_len);
            rep.kept_color_items.push_back("JPEG:APP2_ICC");
            pos += seg_len;
            continue;
        }

        // Metadata segments: APP1..APP15 (E1..EF) and COM (FE)
        if ((marker >= 0xE1 && marker <= 0xEF) || marker == 0xFE) {
            char label[32];
            if (marker == 0xFE) {
                std::snprintf(label, sizeof(label), "JPEG:COM");
            } else {
                std::snprintf(label, sizeof(label), "JPEG:APP%u", static_cast<unsigned>(marker - 0xE0));
            }
            rep.stripped_items.push_back(label);
            rep.metadata_bytes_removed += (2 + seg_len);
            pos += seg_len;
            continue;
        }

        // APP0: keep clean 14-byte JFIF header without embedded thumbnail, drop JFXX
        if (marker == 0xE0) {
            if (payload_len >= 14 && std::memcmp(seg_payload, "JFIF\0", 5) == 0) {
                out.push_back(0xFF);
                out.push_back(0xE0);
                out.push_back(0x00);
                out.push_back(0x10); // length = 16
                append_bytes(out, seg_payload, 12); // JFIF\0 + ver(2) + units(1) + Xdens(2) + Ydens(2)
                out.push_back(0x00); // Xthumbnail = 0
                out.push_back(0x00); // Ythumbnail = 0
                if (seg_len > 16) {
                    rep.stripped_items.push_back("JPEG:APP0_THUMB");
                    rep.metadata_bytes_removed += (seg_len - 16);
                }
            } else {
                rep.stripped_items.push_back("JPEG:APP0");
                rep.metadata_bytes_removed += (2 + seg_len);
            }
            pos += seg_len;
            continue;
        }

        // All structural/coding segments: SOF*, DHT, DQT, DRI, etc.
        out.push_back(0xFF);
        out.push_back(marker);
        append_bytes(out, in.data() + pos, seg_len);
        pos += seg_len;
    }

    if (!seen_eoi) {
        return false;
    }

    if (pos < in.size()) {
        rep.trailing_bytes_removed = in.size() - pos;
        rep.stripped_items.push_back("JPEG:EOF_TRAILING");
    }

    rep.bytes_after = out.size();
    if (report) *report = std::move(rep);
    return true;
}

bool strip_bmp_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report) {
    if (detect_image_format(in) != "BMP" || in.size() < 54) {
        return false;
    }

    MetadataReport rep;
    rep.format = "BMP";
    rep.bytes_before = in.size();

    uint32_t bf_off_bits = read_le32(in.data() + 10);
    uint32_t bi_size = read_le32(in.data() + 14);
    if (bi_size < 40 || bf_off_bits < 14 + bi_size || bf_off_bits > in.size()) {
        return false;
    }

    int32_t width = read_le32_signed(in.data() + 18);
    int32_t height = read_le32_signed(in.data() + 22);
    uint16_t bpp = read_le16(in.data() + 28);
    uint32_t compression = read_le32(in.data() + 30);
    uint32_t img_size = read_le32(in.data() + 34);

    if (width <= 0 || height == 0 || bpp == 0) {
        return false;
    }
    uint64_t abs_h = static_cast<uint64_t>(height < 0 ? -static_cast<int64_t>(height) : static_cast<int64_t>(height));
    uint64_t pixel_bytes = 0;
    if (compression == 0 || compression == 3) {
        uint64_t stride = ((static_cast<uint64_t>(width) * bpp + 31ULL) / 32ULL) * 4ULL;
        pixel_bytes = stride * abs_h;
    } else if (img_size > 0) {
        pixel_bytes = img_size;
    } else {
        pixel_bytes = in.size() - bf_off_bits;
    }

    uint64_t expected_end = static_cast<uint64_t>(bf_off_bits) + pixel_bytes;
    size_t copy_end = static_cast<size_t>(std::min<uint64_t>(expected_end, in.size()));
    out.assign(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(copy_end));

    // Zero DPI resolution fields if non-zero
    if (read_le32(out.data() + 38) != 0 || read_le32(out.data() + 42) != 0) {
        write_le32(out.data() + 38, 0);
        write_le32(out.data() + 42, 0);
        rep.stripped_items.push_back("BMP:DPI");
    }

    write_le32(out.data() + 2, static_cast<uint32_t>(out.size()));

    if (in.size() > copy_end) {
        rep.trailing_bytes_removed = in.size() - copy_end;
        rep.stripped_items.push_back("BMP:EOF_TRAILING");
    }

    rep.bytes_after = out.size();
    if (report) *report = std::move(rep);
    return true;
}

bool strip_webp_metadata(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report,
                         bool keep_color) {
    if (detect_image_format(in) != "WEBP" || in.size() < 12) {
        return false;
    }

    MetadataReport rep;
    rep.format = "WEBP";
    rep.bytes_before = in.size();

    uint32_t riff_size = read_le32(in.data() + 4);
    uint64_t riff_end = std::min<uint64_t>(in.size(), 8ULL + static_cast<uint64_t>(riff_size));

    out.clear();
    out.reserve(in.size());
    append_bytes(out, in.data(), 12);

    size_t pos = 12;
    size_t vp8x_out_offset = std::string::npos;
    bool kept_icc = false;

    while (pos + 8 <= riff_end) {
        char fourcc[5]{};
        std::memcpy(fourcc, in.data() + pos, 4);
        uint32_t chunk_sz = read_le32(in.data() + pos + 4);
        uint64_t padded = static_cast<uint64_t>(chunk_sz) + (chunk_sz & 1U);
        if (pos + 8ULL + padded > riff_end) {
            break;
        }

        bool is_iccp = std::memcmp(fourcc, "ICCP", 4) == 0;
        if (is_webp_image_chunk(fourcc) || (keep_color && is_iccp)) {
            if (std::memcmp(fourcc, "VP8X", 4) == 0 && chunk_sz >= 4) {
                vp8x_out_offset = out.size() + 8;
            }
            if (is_iccp) {
                kept_icc = true;
                rep.kept_color_items.push_back("WEBP:ICCP");
            }
            append_bytes(out, in.data() + pos, static_cast<size_t>(8ULL + padded));
        } else {
            // Whitelist: EXIF, XMP, ICCP (unless kept) and any unknown / private chunk are removed.
            std::string tag = fourcc;
            while (!tag.empty() && tag.back() == ' ') tag.pop_back();
            rep.stripped_items.push_back("WEBP:" + tag);
            rep.metadata_bytes_removed += static_cast<size_t>(8ULL + padded);
        }
        pos += static_cast<size_t>(8ULL + padded);
    }

    if (vp8x_out_offset != std::string::npos && vp8x_out_offset < out.size()) {
        // Clear EXIF (0x08) and XMP (0x04) bits in VP8X flags, and ICC (0x20) unless the profile was kept
        uint8_t clear_mask = static_cast<uint8_t>(0x08 | 0x04 | (kept_icc ? 0x00 : 0x20));
        out[vp8x_out_offset] = static_cast<uint8_t>(out[vp8x_out_offset] & ~clear_mask);
    }

    if (out.size() >= 8) {
        write_le32(out.data() + 4, static_cast<uint32_t>(out.size() - 8));
    }

    if (in.size() > riff_end) {
        rep.trailing_bytes_removed = in.size() - static_cast<size_t>(riff_end);
        rep.stripped_items.push_back("WEBP:EOF_TRAILING");
    }

    rep.bytes_after = out.size();
    if (report) *report = std::move(rep);
    return true;
}

bool strip_metadata_auto(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, MetadataReport* report,
                         bool keep_color) {
    std::string fmt = detect_image_format(in);
    if (fmt == "PNG") return strip_png_metadata(in, out, report, keep_color);
    if (fmt == "JPEG") return strip_jpeg_metadata(in, out, report, keep_color);
    if (fmt == "BMP") return strip_bmp_metadata(in, out, report);
    if (fmt == "WEBP") return strip_webp_metadata(in, out, report, keep_color);
    return false;
}

MetadataReport inspect_image_metadata(const std::vector<uint8_t>& in, bool keep_color) {
    MetadataReport rep;
    std::vector<uint8_t> scratch;
    if (!strip_metadata_auto(in, scratch, &rep, keep_color)) {
        rep.format = detect_image_format(in);
        rep.bytes_before = in.size();
        rep.bytes_after = in.size();
    }
    return rep;
}

} // namespace qqss
