#pragma once

#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace qqss {

class FolderWatcher {
public:
    using NotifyCallback = std::function<void(const std::wstring& summary)>;

    FolderWatcher() = default;
    ~FolderWatcher();

    bool start(const PrivacyConfig& cfg, NotifyCallback cb = nullptr);
    void stop();
    void update_config(const PrivacyConfig& cfg);

    uint64_t cleaned_count() const { return cleaned_count_.load(); }

private:
    struct DirWatchSlot {
        std::wstring dir;
        HANDLE hdir = INVALID_HANDLE_VALUE;
        OVERLAPPED ov{};
        std::vector<uint8_t> buffer;
        bool pending = false;
    };

    static bool issue_watch(DirWatchSlot& slot);
    void worker_loop();
    void process_candidate(const std::wstring& full_path);
    bool should_watch_filename(const std::wstring& filename, const std::vector<std::wstring>& patterns) const;

    // Content hashes of files this watcher already produced. A file whose bytes match is our own output
    // (or an untouched copy of it) and is never purified again, so screenshots are not re-filtered and
    // re-cropped every time an editor, sync client or indexer touches them. Persisted across restarts;
    // only 64-bit hashes are stored, never paths.
    bool is_known_output(uint64_t hash);
    void remember_output(uint64_t hash);
    void load_known_outputs();
    void save_known_outputs_locked();

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> cleaned_count_{0};
    HANDLE stop_event_ = nullptr;
    std::thread worker_;

    std::mutex mu_;
    PrivacyConfig cfg_;
    NotifyCallback notify_cb_;
    std::unordered_set<uint64_t> known_outputs_;
    std::deque<uint64_t> known_order_;
    std::wstring known_store_path_;
    bool known_loaded_ = false;
};

} // namespace qqss
