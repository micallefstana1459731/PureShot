#include "clipboard_guard.h"
#include "gdiplus_codec.h"
#include "image_buffer.h"
#include "launcher.h"
#include "metadata_stripper.h"
#include "watermark_remover.h"

#include <cstring>
#include <vector>

namespace qqss {

namespace {

bool open_clipboard_retry(HWND hwnd) {
    for (int i = 0; i < 6; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(25);
    }
    return false;
}

bool read_hglobal_bytes(HGLOBAL hg, std::vector<uint8_t>& out) {
    if (!hg) return false;
    SIZE_T sz = GlobalSize(hg);
    void* ptr = GlobalLock(hg);
    if (!ptr || sz == 0) {
        if (ptr) GlobalUnlock(hg);
        return false;
    }
    out.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
    GlobalUnlock(hg);
    return true;
}

} // namespace

ClipboardGuard::~ClipboardGuard() {
    stop();
}

bool ClipboardGuard::start(HWND hwnd, const PrivacyConfig& cfg, NotifyCallback cb) {
    if (!hwnd) return false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        hwnd_ = hwnd;
        cfg_ = cfg;
        notify_cb_ = std::move(cb);
    }
    cf_png_ = RegisterClipboardFormatW(L"PNG");
    if (!AddClipboardFormatListener(hwnd)) {
        log_error("AddClipboardFormatListener failed, err=" + std::to_string(GetLastError()));
        return false;
    }
    active_.store(true);
    log_info("ClipboardGuard started.");
    return true;
}

void ClipboardGuard::stop() {
    if (active_.exchange(false) && hwnd_) {
        RemoveClipboardFormatListener(hwnd_);
    }
}

void ClipboardGuard::update_config(const PrivacyConfig& cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    cfg_ = cfg;
}

bool ClipboardGuard::read_clipboard_image(ImageBuffer& out, std::string& source_fmt) {
    if (!open_clipboard_retry(hwnd_)) {
        return false;
    }

    bool ok = false;
    if (cf_png_ != 0 && IsClipboardFormatAvailable(cf_png_)) {
        HANDLE h = GetClipboardData(cf_png_);
        std::vector<uint8_t> bytes;
        if (read_hglobal_bytes(h, bytes) && decode_image_bytes(bytes, out, nullptr)) {
            source_fmt = "PNG";
            ok = true;
        }
    }

    if (!ok && IsClipboardFormatAvailable(CF_DIBV5)) {
        HANDLE h = GetClipboardData(CF_DIBV5);
        SIZE_T sz = h ? GlobalSize(h) : 0;
        void* ptr = h ? GlobalLock(h) : nullptr;
        if (ptr && sz > 0) {
            if (dib_to_image_buffer(ptr, sz, out)) {
                source_fmt = "DIBV5";
                ok = true;
            }
            GlobalUnlock(h);
        }
    }

    if (!ok && IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE h = GetClipboardData(CF_DIB);
        SIZE_T sz = h ? GlobalSize(h) : 0;
        void* ptr = h ? GlobalLock(h) : nullptr;
        if (ptr && sz > 0) {
            if (dib_to_image_buffer(ptr, sz, out)) {
                source_fmt = "DIB";
                ok = true;
            }
            GlobalUnlock(h);
        }
    }

    CloseClipboard();
    return ok;
}

bool ClipboardGuard::write_clipboard_image(const ImageBuffer& img, bool strip_meta) {
    HGLOBAL dib = image_buffer_to_dib_hglobal(img);
    if (!dib) return false;

    HGLOBAL png_hg = nullptr;
    if (cf_png_ != 0) {
        std::vector<uint8_t> png_bytes;
        if (encode_png_bytes(img, png_bytes, strip_meta) && !png_bytes.empty()) {
            png_hg = GlobalAlloc(GMEM_MOVEABLE, png_bytes.size());
            if (png_hg) {
                void* p = GlobalLock(png_hg);
                if (p) {
                    std::memcpy(p, png_bytes.data(), png_bytes.size());
                    GlobalUnlock(png_hg);
                } else {
                    GlobalFree(png_hg);
                    png_hg = nullptr;
                }
            }
        }
    }

    if (!open_clipboard_retry(hwnd_)) {
        GlobalFree(dib);
        if (png_hg) GlobalFree(png_hg);
        return false;
    }

    EmptyClipboard();
    bool dib_ok = (SetClipboardData(CF_DIB, dib) != nullptr);
    if (!dib_ok) {
        GlobalFree(dib);
    }
    if (png_hg) {
        if (!SetClipboardData(cf_png_, png_hg)) {
            GlobalFree(png_hg);
        }
    }
    CloseClipboard();
    return dib_ok;
}

void ClipboardGuard::on_clipboard_update() {
    if (!active_.load() || self_writing_.load()) return;

    PrivacyConfig cfg;
    NotifyCallback cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        cb = notify_cb_;
    }

    if (!cfg.enabled || !cfg.watch_clipboard) return;
    if (!cfg.strip_metadata && (!cfg.remove_watermark || cfg.watermark_level == WatermarkLevel::MetadataOnly)) {
        return;
    }
    if (cfg.clipboard_scope == "qqscreenshot" && !is_process_running(L"QQScreenShot.exe")) {
        return;
    }

    DWORD seq = GetClipboardSequenceNumber();
    if (seq != 0 && seq == last_written_seq_) {
        return;
    }

    bool has_image = (cf_png_ != 0 && IsClipboardFormatAvailable(cf_png_)) ||
                     IsClipboardFormatAvailable(CF_DIBV5) ||
                     IsClipboardFormatAvailable(CF_DIB);
    if (!has_image) return;

    ImageBuffer img;
    std::string source_fmt;
    if (!read_clipboard_image(img, source_fmt)) {
        return;
    }

    uint64_t hash = img.content_hash();
    ULONGLONG now = GetTickCount64();
    if (hash == last_clean_hash_ && (now - last_clean_tick_) < 4000) {
        return;
    }

    PurifyOptions opts;
    opts.strip_metadata = cfg.strip_metadata;
    opts.remove_watermark = cfg.remove_watermark;
    opts.level = cfg.watermark_level;
    opts.allow_micro_crop = cfg.allow_micro_crop;

    PurifyStats stats;
    if (!purify_image(img, opts, &stats)) {
        return;
    }

    uint64_t new_hash = img.content_hash();

    self_writing_.store(true);
    bool wrote = write_clipboard_image(img, cfg.strip_metadata);
    if (wrote) {
        last_written_seq_ = GetClipboardSequenceNumber();
        last_clean_hash_ = new_hash;
        last_clean_tick_ = GetTickCount64();
    }
    self_writing_.store(false);

    if (wrote) {
        cleaned_count_.fetch_add(1);
        log_info("Cleaned clipboard screenshot (" + source_fmt + " " +
                 std::to_string(stats.orig_width) + "x" + std::to_string(stats.orig_height) +
                 " -> " + std::to_string(stats.final_width) + "x" + std::to_string(stats.final_height) +
                 ", level=" + watermark_level_to_string(cfg.watermark_level) + ")");
        if (cfg.notify_on_clean && cb) {
            std::wstring msg = L"已自动净化剪贴板截图 (" +
                               std::to_wstring(stats.final_width) + L"×" + std::to_wstring(stats.final_height) +
                               L" | " + utf8_to_wide(watermark_level_to_string(cfg.watermark_level)) + L")";
            cb(msg);
        }
    }
}

} // namespace qqss
