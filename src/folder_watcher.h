#pragma once

#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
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
    struct FileStamp {
        uint64_t size = 0;
        uint64_t mtime = 0;
        ULONGLONG tick = 0;
    };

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

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> cleaned_count_{0};
    HANDLE stop_event_ = nullptr;
    std::thread worker_;

    std::mutex mu_;
    PrivacyConfig cfg_;
    NotifyCallback notify_cb_;
    std::map<std::wstring, FileStamp> seen_files_;
};

} // namespace qqss
