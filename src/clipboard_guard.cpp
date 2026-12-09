#include "clipboard_guard.h"
#include "clipboard_policy.h"
#include "gdiplus_codec.h"
#include "image_buffer.h"
#include "launcher.h"
#include "metadata_stripper.h"
#include "watermark_remover.h"

#include <cstring>
#include <vector>

namespace qqss {

struct ClipboardGuard::Job {
    DWORD seq = 0;              // clipboard sequence number at snapshot time
    uint64_t generation = 0;
    std::string source_fmt;     // "PNG" / "DIBV5" / "DIB"
    std::vector<uint8_t> bytes; // raw clipboard payload copy
    PrivacyConfig cfg;
};

struct ClipboardGuard::Result {
    DWORD seq = 0;
    uint64_t generation = 0;
    std::string source_fmt;
    PrivacyConfig cfg;
    PurifyStats stats;
    std::vector<uint8_t> dib;   // packed CF_DIB (BITMAPINFOHEADER + 24bpp bottom-up rows)
    std::vector<uint8_t> png;   // metadata-free PNG stream (keeps alpha)
};

namespace {

bool open_clipboard_retry(HWND hwnd) {
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(15);
    }
    return false;
}

bool copy_clipboard_bytes(UINT fmt, std::vector<uint8_t>& out) {
    HANDLE h = GetClipboardData(fmt);
    if (!h) return false;
    SIZE_T sz = GlobalSize(h);
    void* ptr = GlobalLock(h);
    if (!ptr) return false;
    bool ok = sz > 0;
    if (ok) out.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
    GlobalUnlock(h);
    return ok;
}

std::vector<ClipFormatInfo> list_clipboard_formats() {
    std::vector<ClipFormatInfo> out;
    UINT count = 0;
    GetUpdatedClipboardFormats(nullptr, 0, &count);
    if (count == 0) return out;
    std::vector<UINT> ids(count + 8);
    UINT got = 0;
    if (!GetUpdatedClipboardFormats(ids.data(), static_cast<UINT>(ids.size()), &got)) return out;
    out.reserve(got);
    for (UINT i = 0; i < got; ++i) {
        ClipFormatInfo info;
        info.id = ids[i];
        if (ids[i] >= 0xC000) {
            wchar_t name[256]{};
            int n = GetClipboardFormatNameW(ids[i], name, 255);
            if (n > 0) info.name.assign(name, static_cast<size_t>(n));
        }
        out.push_back(std::move(info));
    }
    return out;
}

HGLOBAL make_hglobal(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return nullptr;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hg) return nullptr;
    void* p = GlobalLock(hg);
    if (!p) {
        GlobalFree(hg);
        return nullptr;
    }
    std::memcpy(p, bytes.data(), bytes.size());
    GlobalUnlock(hg);
    return hg;
}

std::vector<uint8_t> hglobal_to_bytes(HGLOBAL hg) {
    std::vector<uint8_t> out;
    if (!hg) return out;
    SIZE_T sz = GlobalSize(hg);
    void* p = GlobalLock(hg);
    if (p && sz > 0) out.assign(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + sz);
    if (p) GlobalUnlock(hg);
    return out;
}

} // namespace

ClipboardGuard::ClipboardGuard() = default;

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
        stopping_ = false;
    }
    cf_png_ = RegisterClipboardFormatW(L"PNG");
    if (!AddClipboardFormatListener(hwnd)) {
        log_error("AddClipboardFormatListener failed, err=" + std::to_string(GetLastError()));
        return false;
    }
    worker_ = std::thread(&ClipboardGuard::worker_loop, this);
    active_.store(true);
    log_info("ClipboardGuard started.");
    return true;
}

void ClipboardGuard::stop() {
    if (active_.exchange(false) && hwnd_) {
        RemoveClipboardFormatListener(hwnd_);
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        stopping_ = true;
        pending_.reset();
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ClipboardGuard::update_config(const PrivacyConfig& cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    cfg_ = cfg;
}

bool ClipboardGuard::snapshot_clipboard(Job& job) {
    if (!open_clipboard_retry(hwnd_)) {
        return false;
    }
    // Read the sequence number while we own the clipboard so it matches the bytes we copy.
    job.seq = GetClipboardSequenceNumber();
    bool ok = false;
    if (cf_png_ != 0 && IsClipboardFormatAvailable(cf_png_) && copy_clipboard_bytes(cf_png_, job.bytes)) {
        job.source_fmt = "PNG";
        ok = true;
    }
    if (!ok && IsClipboardFormatAvailable(CF_DIBV5) && copy_clipboard_bytes(CF_DIBV5, job.bytes)) {
        job.source_fmt = "DIBV5";
        ok = true;
    }
    if (!ok && IsClipboardFormatAvailable(CF_DIB) && copy_clipboard_bytes(CF_DIB, job.bytes)) {
        job.source_fmt = "DIB";
        ok = true;
    }
    CloseClipboard();
    return ok;
}

void ClipboardGuard::on_clipboard_update() {
    if (!active_.load()) return;

    PrivacyConfig cfg;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
    }

    if (!cfg.enabled || !cfg.watch_clipboard) return;
    if (!cfg.strip_metadata && (!cfg.remove_watermark || cfg.watermark_level == WatermarkLevel::MetadataOnly)) {
        return;
    }

    DWORD seq = GetClipboardSequenceNumber();
    if (seq != 0 && seq == last_written_seq_) {
        return; // our own write-back
    }
    if (cfg.clipboard_scope == "qqscreenshot" && !is_process_running(L"QQScreenShot.exe")) {
        return;
    }

    ClipboardDecision decision = classify_clipboard(list_clipboard_formats(), cfg.clipboard_skip_rich);
    if (decision != ClipboardDecision::Process) {
        if (decision != ClipboardDecision::NoImage) {
            log_info(std::string("Clipboard image left untouched (") + clipboard_decision_to_string(decision) + ").");
        }
        return;
    }

    auto job = std::make_unique<Job>();
    if (!snapshot_clipboard(*job)) return;
    job->cfg = cfg;
    job->generation = generation_.fetch_add(1) + 1;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stopping_) return;
        pending_ = std::move(job); // supersede anything not yet started
    }
    cv_.notify_one();
}

void ClipboardGuard::worker_loop() {
    for (;;) {
        std::unique_ptr<Job> job;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return stopping_ || pending_ != nullptr; });
            if (stopping_) return;
            job = std::move(pending_);
        }

        ImageBuffer img;
        bool decoded = false;
        if (job->source_fmt == "PNG") {
            decoded = decode_image_bytes(job->bytes, img, nullptr);
        } else {
            decoded = dib_to_image_buffer(job->bytes.data(), job->bytes.size(), img);
        }
        job->bytes.clear();
        job->bytes.shrink_to_fit();
        if (!decoded) {
            log_warn("Clipboard image could not be decoded (" + job->source_fmt + ").");
            continue;
        }

        PurifyOptions opts;
        opts.strip_metadata = job->cfg.strip_metadata;
        opts.remove_watermark = job->cfg.remove_watermark;
        opts.level = job->cfg.watermark_level;
        opts.allow_micro_crop = job->cfg.allow_micro_crop;

        auto res = std::make_unique<Result>();
        if (!purify_image(img, opts, &res->stats)) continue;
        if (generation_.load() != job->generation) continue; // a newer copy arrived meanwhile

        HGLOBAL dib = image_buffer_to_dib_hglobal(img);
        res->dib = hglobal_to_bytes(dib);
        if (dib) GlobalFree(dib);
        if (res->dib.empty()) continue;
        if (cf_png_ != 0) {
            encode_png_bytes(img, res->png, job->cfg.strip_metadata);
        }

        res->seq = job->seq;
        res->generation = job->generation;
        res->source_fmt = job->source_fmt;
        res->cfg = job->cfg;

        Result* raw = res.release();
        if (!PostMessageW(hwnd_, WM_CLIPBOARD_PURIFIED, 0, reinterpret_cast<LPARAM>(raw))) {
            delete raw;
        }
    }
}

bool ClipboardGuard::write_back(const Result& res) {
    if (!open_clipboard_retry(hwnd_)) return false;

    // While we hold the clipboard nobody else can change it: if the sequence number moved since the
    // snapshot, the user copied something newer and we must not overwrite it with an older screenshot.
    if (GetClipboardSequenceNumber() != res.seq) {
        CloseClipboard();
        log_info("Clipboard changed while cleaning; stale result discarded.");
        return false;
    }

    HGLOBAL dib = make_hglobal(res.dib);
    HGLOBAL png = make_hglobal(res.png);
    if (!dib) {
        if (png) GlobalFree(png);
        CloseClipboard();
        return false;
    }

    EmptyClipboard();
    bool dib_ok = (SetClipboardData(CF_DIB, dib) != nullptr);
    if (!dib_ok) GlobalFree(dib);
    if (png && !SetClipboardData(cf_png_, png)) GlobalFree(png);
    CloseClipboard();
    return dib_ok;
}

void ClipboardGuard::on_purify_result(LPARAM lp) {
    std::unique_ptr<Result> res(reinterpret_cast<Result*>(lp));
    if (!res || !active_.load()) return;
    if (res->generation != generation_.load()) return;

    PrivacyConfig cfg;
    NotifyCallback cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        cb = notify_cb_;
    }
    if (!cfg.enabled || !cfg.watch_clipboard) return;

    if (!write_back(*res)) return;
    last_written_seq_ = GetClipboardSequenceNumber();

    cleaned_count_.fetch_add(1);
    const PurifyStats& st = res->stats;
    log_info("Cleaned clipboard screenshot (" + res->source_fmt + " " +
             std::to_string(st.orig_width) + "x" + std::to_string(st.orig_height) +
             " -> " + std::to_string(st.final_width) + "x" + std::to_string(st.final_height) +
             ", level=" + watermark_level_to_string(res->cfg.watermark_level) + ")");
    if (cfg.notify_on_clean && cb) {
        std::wstring msg = L"已自动净化剪贴板截图 (" +
                           std::to_wstring(st.final_width) + L"×" + std::to_wstring(st.final_height) +
                           L" | " + utf8_to_wide(watermark_level_to_string(res->cfg.watermark_level)) + L")";
        cb(msg);
    }
}

} // namespace qqss
