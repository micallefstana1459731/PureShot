#pragma once

#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace qqss {

class ClipboardGuard {
public:
    using NotifyCallback = std::function<void(const std::wstring& summary)>;

    ClipboardGuard() = default;
    ~ClipboardGuard();

    bool start(HWND hwnd, const PrivacyConfig& cfg, NotifyCallback cb = nullptr);
    void stop();
    void update_config(const PrivacyConfig& cfg);
    void on_clipboard_update();

    uint64_t cleaned_count() const { return cleaned_count_.load(); }

private:
    bool read_clipboard_image(struct ImageBuffer& out, std::string& source_fmt);
    bool write_clipboard_image(const struct ImageBuffer& img, bool strip_meta);

    HWND hwnd_ = nullptr;
    UINT cf_png_ = 0;
    std::atomic<bool> active_{false};
    std::atomic<bool> self_writing_{false};
    std::atomic<uint64_t> cleaned_count_{0};

    std::mutex mu_;
    PrivacyConfig cfg_;
    NotifyCallback notify_cb_;
    DWORD last_written_seq_ = 0;
    uint64_t last_clean_hash_ = 0;
    ULONGLONG last_clean_tick_ = 0;
};

} // namespace qqss
