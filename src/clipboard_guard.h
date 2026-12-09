#pragma once

#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace qqss {

// Posted to the owner window when a background purification finished. LPARAM = ClipboardResult*
// (ownership passes to the window; hand it back via ClipboardGuard::on_purify_result).
constexpr UINT WM_CLIPBOARD_PURIFIED = WM_APP + 103;

class ClipboardGuard {
public:
    using NotifyCallback = std::function<void(const std::wstring& summary)>;

    struct Job;
    struct Result;

    ClipboardGuard();
    ~ClipboardGuard();

    bool start(HWND hwnd, const PrivacyConfig& cfg, NotifyCallback cb = nullptr);
    void stop();
    void update_config(const PrivacyConfig& cfg);

    // UI thread: WM_CLIPBOARDUPDATE. Only snapshots raw clipboard bytes; heavy work runs on the worker.
    void on_clipboard_update();
    // UI thread: WM_CLIPBOARD_PURIFIED. Writes the cleaned image back if the clipboard is unchanged.
    void on_purify_result(LPARAM lp);

    uint64_t cleaned_count() const { return cleaned_count_.load(); }

private:
    bool snapshot_clipboard(Job& job);
    void worker_loop();
    bool write_back(const Result& res);

    HWND hwnd_ = nullptr;
    UINT cf_png_ = 0;
    std::atomic<bool> active_{false};
    std::atomic<uint64_t> cleaned_count_{0};

    std::mutex mu_;
    PrivacyConfig cfg_;
    NotifyCallback notify_cb_;

    // Worker queue: only the most recent snapshot is kept; older pending work is superseded.
    std::thread worker_;
    std::condition_variable cv_;
    std::unique_ptr<Job> pending_;
    bool stopping_ = false;
    std::atomic<uint64_t> generation_{0};

    DWORD last_written_seq_ = 0; // UI thread only
};

} // namespace qqss
