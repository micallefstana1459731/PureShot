#include "gdiplus_codec.h"
#include "metadata_stripper.h"

#include <algorithm>
#include <memory>
using std::min;
using std::max;

#include <objidl.h>
#include <gdiplus.h>

#include <cstdlib>
#include <cstring>

namespace qqss {

namespace {

bool get_encoder_clsid(const wchar_t* mime_type, CLSID* out_clsid) {
    UINT num = 0;
    UINT size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
        return false;
    }
    std::vector<uint8_t> buf(size);
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok) {
        return false;
    }
    for (UINT i = 0; i < num; ++i) {
        if (codecs[i].MimeType && wcscmp(codecs[i].MimeType, mime_type) == 0) {
            *out_clsid = codecs[i].Clsid;
            return true;
        }
    }
    return false;
}

bool read_hglobal_bytes(HGLOBAL hg, std::vector<uint8_t>& out) {
    if (!hg) return false;
    SIZE_T sz = GlobalSize(hg);
    void* ptr = GlobalLock(hg);
    if (!ptr) return false;
    out.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
    GlobalUnlock(hg);
    return !out.empty();
}

bool bitmap_to_image_buffer(Gdiplus::Bitmap& bmp, ImageBuffer& out) {
    UINT w = bmp.GetWidth();
    UINT h = bmp.GetHeight();
    if (w == 0 || h == 0 || w > 32768 || h > 32768) {
        return false;
    }

    Gdiplus::PixelFormat src_fmt = bmp.GetPixelFormat();
    bool src_has_alpha = (src_fmt & PixelFormatAlpha) != 0;

    Gdiplus::Rect rect(0, 0, static_cast<INT>(w), static_cast<INT>(h));
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return false;
    }

    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    bool real_alpha = false;

    const auto* base = static_cast<const uint8_t*>(bd.Scan0);
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* row = (bd.Stride >= 0)
            ? base + static_cast<size_t>(y) * static_cast<size_t>(bd.Stride)
            : base + static_cast<size_t>(h - 1 - y) * static_cast<size_t>(-bd.Stride);
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        for (UINT x = 0; x < w; ++x) {
            uint8_t b = row[x * 4 + 0];
            uint8_t g = row[x * 4 + 1];
            uint8_t r = row[x * 4 + 2];
            uint8_t a = src_has_alpha ? row[x * 4 + 3] : 255;
            if (a < 252) {
                real_alpha = true;
            }
            dst[x * 4 + 0] = r;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = b;
            dst[x * 4 + 3] = a;
        }
    }

    bmp.UnlockBits(&bd);
    out.has_alpha = real_alpha;
    return true;
}

std::unique_ptr<Gdiplus::Bitmap> image_buffer_to_bitmap(const ImageBuffer& img, bool use_alpha) {
    if (img.empty()) return nullptr;
    Gdiplus::PixelFormat fmt = use_alpha ? PixelFormat32bppARGB : PixelFormat24bppRGB;
    auto bmp = std::make_unique<Gdiplus::Bitmap>(img.width, img.height, fmt);
    if (bmp->GetLastStatus() != Gdiplus::Ok) return nullptr;

    Gdiplus::Rect rect(0, 0, img.width, img.height);
    Gdiplus::BitmapData bd{};
    if (bmp->LockBits(&rect, Gdiplus::ImageLockModeWrite, fmt, &bd) != Gdiplus::Ok) {
        return nullptr;
    }

    auto* base = static_cast<uint8_t*>(bd.Scan0);
    for (int y = 0; y < img.height; ++y) {
        const uint8_t* src = img.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(img.width) * 4;
        uint8_t* dst = base + static_cast<size_t>(y) * static_cast<size_t>(bd.Stride);
        if (use_alpha) {
            for (int x = 0; x < img.width; ++x) {
                dst[x * 4 + 0] = src[x * 4 + 2];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + 0];
                dst[x * 4 + 3] = src[x * 4 + 3];
            }
        } else {
            for (int x = 0; x < img.width; ++x) {
                dst[x * 3 + 0] = src[x * 4 + 2];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 0];
            }
        }
    }

    bmp->UnlockBits(&bd);
    return bmp;
}

int shift_for_mask(uint32_t mask) {
    if (mask == 0) return 0;
    int s = 0;
    while ((mask & 1U) == 0) {
        mask >>= 1U;
        ++s;
    }
    return s;
}

} // namespace

GdiplusScope::GdiplusScope() {
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) == Gdiplus::Ok) {
        ok_ = true;
    }
}

GdiplusScope::~GdiplusScope() {
    if (ok_) {
        Gdiplus::GdiplusShutdown(token_);
    }
}

bool decode_image_bytes(const std::vector<uint8_t>& bytes, ImageBuffer& out, std::string* detected_format) {
    if (bytes.empty()) return false;
    if (detected_format) {
        *detected_format = detect_image_format(bytes);
    }

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hg) return false;
    void* mem = GlobalLock(hg);
    if (!mem) {
        GlobalFree(hg);
        return false;
    }
    std::memcpy(mem, bytes.data(), bytes.size());
    GlobalUnlock(hg);

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &stream)) || !stream) {
        GlobalFree(hg);
        return false;
    }

    bool ok = false;
    for (BOOL color_managed : {TRUE, FALSE}) {
        LARGE_INTEGER zero{};
        stream->Seek(zero, STREAM_SEEK_SET, nullptr);
        std::unique_ptr<Gdiplus::Bitmap> bmp(Gdiplus::Bitmap::FromStream(stream, color_managed));
        if (bmp && bmp->GetLastStatus() == Gdiplus::Ok && bitmap_to_image_buffer(*bmp, out)) {
            ok = true;
            break;
        }
    }
    stream->Release();
    return ok;
}

bool encode_png_bytes(const ImageBuffer& img, std::vector<uint8_t>& out, bool strip_meta) {
    CLSID clsid{};
    if (!get_encoder_clsid(L"image/png", &clsid)) return false;

    auto bmp = image_buffer_to_bitmap(img, img.has_alpha);
    if (!bmp) return false;

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;

    bool saved = (bmp->Save(stream, &clsid, nullptr) == Gdiplus::Ok);
    std::vector<uint8_t> raw;
    if (saved) {
        HGLOBAL hg = nullptr;
        if (SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg) {
            saved = read_hglobal_bytes(hg, raw);
        } else {
            saved = false;
        }
    }
    stream->Release();
    if (!saved) return false;

    if (strip_meta) {
        if (!strip_png_metadata(raw, out, nullptr)) {
            out = std::move(raw);
        }
    } else {
        out = std::move(raw);
    }
    return !out.empty();
}

bool encode_jpeg_bytes(const ImageBuffer& img, int quality, std::vector<uint8_t>& out, bool strip_meta) {
    CLSID clsid{};
    if (!get_encoder_clsid(L"image/jpeg", &clsid)) return false;

    auto bmp = image_buffer_to_bitmap(img, false);
    if (!bmp) return false;

    ULONG q = static_cast<ULONG>(std::max(1, std::min(100, quality)));
    Gdiplus::EncoderParameters params{};
    params.Count = 1;
    params.Parameter[0].Guid = Gdiplus::EncoderQuality;
    params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &q;

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;

    bool saved = (bmp->Save(stream, &clsid, &params) == Gdiplus::Ok);
    std::vector<uint8_t> raw;
    if (saved) {
        HGLOBAL hg = nullptr;
        if (SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg) {
            saved = read_hglobal_bytes(hg, raw);
        } else {
            saved = false;
        }
    }
    stream->Release();
    if (!saved) return false;

    if (strip_meta) {
        if (!strip_jpeg_metadata(raw, out, nullptr)) {
            out = std::move(raw);
        }
    } else {
        out = std::move(raw);
    }
    return !out.empty();
}

bool encode_bmp_bytes(const ImageBuffer& img, std::vector<uint8_t>& out) {
    if (img.empty()) return false;
    uint32_t stride = ((static_cast<uint32_t>(img.width) * 3U + 3U) / 4U) * 4U;
    uint32_t pixel_bytes = stride * static_cast<uint32_t>(img.height);
    uint32_t total_size = 14U + 40U + pixel_bytes;

    out.assign(total_size, 0);

    // BITMAPFILEHEADER
    out[0] = 'B';
    out[1] = 'M';
    std::memcpy(out.data() + 2, &total_size, 4);
    uint32_t off_bits = 54U;
    std::memcpy(out.data() + 10, &off_bits, 4);

    // BITMAPINFOHEADER
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = img.width;
    bih.biHeight = img.height; // positive = bottom-up
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = pixel_bytes;
    bih.biXPelsPerMeter = 0;
    bih.biYPelsPerMeter = 0;
    std::memcpy(out.data() + 14, &bih, sizeof(bih));

    for (int y = 0; y < img.height; ++y) {
        const uint8_t* src = img.pixels.data() + static_cast<size_t>(img.height - 1 - y) * static_cast<size_t>(img.width) * 4;
        uint8_t* dst = out.data() + 54U + static_cast<size_t>(y) * stride;
        for (int x = 0; x < img.width; ++x) {
            dst[x * 3 + 0] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 0];
        }
    }
    return true;
}

bool encode_tiff_bytes(const ImageBuffer& img, std::vector<uint8_t>& out) {
    CLSID clsid{};
    if (!get_encoder_clsid(L"image/tiff", &clsid)) return false;

    auto bmp = image_buffer_to_bitmap(img, img.has_alpha);
    if (!bmp) return false;

    ULONG compression = Gdiplus::EncoderValueCompressionLZW;
    Gdiplus::EncoderParameters params{};
    params.Count = 1;
    params.Parameter[0].Guid = Gdiplus::EncoderCompression;
    params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &compression;

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;
    bool saved = (bmp->Save(stream, &clsid, &params) == Gdiplus::Ok);
    if (saved) {
        HGLOBAL hg = nullptr;
        saved = SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg && read_hglobal_bytes(hg, out);
    }
    stream->Release();
    return saved && !out.empty();
}

bool dib_to_image_buffer(const void* dib_ptr, size_t dib_size, ImageBuffer& out) {
    if (!dib_ptr || dib_size < sizeof(BITMAPINFOHEADER)) return false;

    const auto* base = static_cast<const uint8_t*>(dib_ptr);
    BITMAPINFOHEADER bih{};
    std::memcpy(&bih, base, sizeof(BITMAPINFOHEADER));
    if (bih.biSize < sizeof(BITMAPINFOHEADER) || bih.biSize > dib_size) return false;
    if (bih.biWidth <= 0 || bih.biHeight == 0) return false;

    int w = bih.biWidth;
    bool top_down = (bih.biHeight < 0);
    int h = std::abs(bih.biHeight);
    if (w > 32768 || h > 32768) return false;

    if ((bih.biBitCount == 24 || bih.biBitCount == 32) &&
        (bih.biCompression == BI_RGB || bih.biCompression == BI_BITFIELDS)) {
        size_t palette_offset = bih.biSize;
        uint32_t r_mask = 0x00FF0000U, g_mask = 0x0000FF00U, b_mask = 0x000000FFU, a_mask = 0xFF000000U;
        if (bih.biCompression == BI_BITFIELDS) {
            if (bih.biSize == sizeof(BITMAPINFOHEADER)) {
                if (palette_offset + 12 > dib_size) return false;
                std::memcpy(&r_mask, base + palette_offset, 4);
                std::memcpy(&g_mask, base + palette_offset + 4, 4);
                std::memcpy(&b_mask, base + palette_offset + 8, 4);
                a_mask = 0;
                palette_offset += 12;
            } else if (bih.biSize >= sizeof(BITMAPV4HEADER)) {
                BITMAPV4HEADER v4{};
                std::memcpy(&v4, base, sizeof(BITMAPV4HEADER));
                r_mask = v4.bV4RedMask;
                g_mask = v4.bV4GreenMask;
                b_mask = v4.bV4BlueMask;
                a_mask = v4.bV4AlphaMask;
            }
        }

        uint32_t clr_used = bih.biClrUsed;
        size_t color_table_bytes = static_cast<size_t>(clr_used) * 4ULL;
        size_t pixel_offset = palette_offset + color_table_bytes;
        size_t stride = ((static_cast<size_t>(w) * bih.biBitCount + 31U) / 32U) * 4U;
        if (pixel_offset + stride * static_cast<size_t>(h) > dib_size) {
            return false;
        }

        out.width = w;
        out.height = h;
        out.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        bool real_alpha = false;

        int rs = shift_for_mask(r_mask);
        int gs = shift_for_mask(g_mask);
        int bs = shift_for_mask(b_mask);
        int as = shift_for_mask(a_mask);

        for (int y = 0; y < h; ++y) {
            int src_y = top_down ? y : (h - 1 - y);
            const uint8_t* row = base + pixel_offset + static_cast<size_t>(src_y) * stride;
            uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
            if (bih.biBitCount == 24) {
                for (int x = 0; x < w; ++x) {
                    dst[x * 4 + 0] = row[x * 3 + 2];
                    dst[x * 4 + 1] = row[x * 3 + 1];
                    dst[x * 4 + 2] = row[x * 3 + 0];
                    dst[x * 4 + 3] = 255;
                }
            } else {
                for (int x = 0; x < w; ++x) {
                    uint32_t px = 0;
                    std::memcpy(&px, row + x * 4, 4);
                    uint8_t r = static_cast<uint8_t>((px & r_mask) >> rs);
                    uint8_t g = static_cast<uint8_t>((px & g_mask) >> gs);
                    uint8_t b = static_cast<uint8_t>((px & b_mask) >> bs);
                    uint8_t a = 255;
                    if (bih.biCompression == BI_BITFIELDS && a_mask != 0) {
                        a = static_cast<uint8_t>((px & a_mask) >> as);
                    } else if (bih.biCompression == BI_RGB && bih.biSize >= sizeof(BITMAPV5HEADER)) {
                        a = static_cast<uint8_t>((px >> 24) & 0xFF);
                        if (a == 0) a = 255; // Many screenshots set alpha byte to 0 in BI_RGB 32bpp
                    }
                    if (a < 252) real_alpha = true;
                    dst[x * 4 + 0] = r;
                    dst[x * 4 + 1] = g;
                    dst[x * 4 + 2] = b;
                    dst[x * 4 + 3] = a;
                }
            }
        }
        out.has_alpha = real_alpha;
        return true;
    }

    // Fallback for indexed / compressed / 16bpp DIBs
    size_t clr_count = bih.biClrUsed;
    if (clr_count == 0 && bih.biBitCount <= 8) {
        clr_count = 1ULL << bih.biBitCount;
    }
    size_t extra_masks = (bih.biCompression == BI_BITFIELDS && bih.biSize == sizeof(BITMAPINFOHEADER)) ? 12 : 0;
    size_t bits_off = bih.biSize + extra_masks + clr_count * 4;
    if (bits_off >= dib_size) return false;

    std::unique_ptr<Gdiplus::Bitmap> bmp(Gdiplus::Bitmap::FromBITMAPINFO(
        reinterpret_cast<const BITMAPINFO*>(base),
        const_cast<uint8_t*>(base + bits_off)));
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) return false;
    return bitmap_to_image_buffer(*bmp, out);
}

HGLOBAL image_buffer_to_dib_hglobal(const ImageBuffer& img) {
    if (img.empty()) return nullptr;
    uint32_t stride = ((static_cast<uint32_t>(img.width) * 3U + 3U) / 4U) * 4U;
    uint32_t pixel_bytes = stride * static_cast<uint32_t>(img.height);
    SIZE_T total = sizeof(BITMAPINFOHEADER) + pixel_bytes;

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, total);
    if (!hg) return nullptr;
    auto* dst_base = static_cast<uint8_t*>(GlobalLock(hg));
    if (!dst_base) {
        GlobalFree(hg);
        return nullptr;
    }

    std::memset(dst_base, 0, total);
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = img.width;
    bih.biHeight = img.height;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = pixel_bytes;
    std::memcpy(dst_base, &bih, sizeof(bih));

    for (int y = 0; y < img.height; ++y) {
        const uint8_t* src = img.pixels.data() + static_cast<size_t>(img.height - 1 - y) * static_cast<size_t>(img.width) * 4;
        uint8_t* dst = dst_base + sizeof(BITMAPINFOHEADER) + static_cast<size_t>(y) * stride;
        for (int x = 0; x < img.width; ++x) {
            dst[x * 3 + 0] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 0];
        }
    }

    GlobalUnlock(hg);
    return hg;
}

} // namespace qqss
