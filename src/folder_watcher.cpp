#include "folder_watcher.h"
#include "watermark_remover.h"

#include <algorithm>
#include <cstring>

namespace qqss {

namespace {

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& ch : s) ch = static_cast<wchar_t>(towlower(ch));
    return s;
}

bool has_supported_image_ext(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = to_lower_w(path.substr(dot));
    return ext == L".png" || ext == L".jpg" || ext == L".jpeg" ||
           ext == L".bmp" || ext == L".webp" || ext == L".tif" || ext == L".tiff";
}

bool get_file_stat(const std::wstring& path, uint64_t& out_size, uint64_t& out_mtime) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    out_size = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    out_mtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                fad.ftLastWriteTime.dwLowDateTime;
    return true;
}

bool wait_for_file_ready(const std::wstring& path) {
    for (int attempt = 0; attempt < 25; ++attempt) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            return true;
        }
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        Sleep(100);
    }
    return false;
}

void backup_file_if_requested(const std::wstring& full_path) {
    size_t slash = full_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    std::wstring dir = full_path.substr(0, slash);
    std::wstring name = full_path.substr(slash + 1);
    std::wstring backup_dir = dir + L"\\.privacy_backup";
    CreateDirectoryW(backup_dir.c_str(), nullptr);
    std::wstring dst = backup_dir + L"\\" + name;
    if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t suffix[64];
        swprintf(suffix, 64, L".%04u%02u%02u_%02u%02u%02u",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        dst += suffix;
    }
    CopyFileW(full_path.c_str(), dst.c_str(), FALSE);
}

} // namespace

bool FolderWatcher::issue_watch(DirWatchSlot& slot) {
    ResetEvent(slot.ov.hEvent);
    DWORD bytes = 0;
    BOOL ok = ReadDirectoryChangesW(
        slot.hdir,
        slot.buffer.data(),
        static_cast<DWORD>(slot.buffer.size()),
        FALSE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
        &bytes,
        &slot.ov,
        nullptr);
    slot.pending = (ok == TRUE || GetLastError() == ERROR_IO_PENDING);
    return slot.pending;
}

FolderWatcher::~FolderWatcher() {
    stop();
}

bool FolderWatcher::start(const PrivacyConfig& cfg, NotifyCallback cb) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg_ = cfg;
        notify_cb_ = std::move(cb);
    }
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) return false;

    running_.store(true);
    worker_ = std::thread(&FolderWatcher::worker_loop, this);
    log_info("FolderWatcher started.");
    return true;
}

void FolderWatcher::stop() {
    if (running_.exchange(false)) {
        if (stop_event_) SetEvent(stop_event_);
        if (worker_.joinable()) worker_.join();
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
}

void FolderWatcher::update_config(const PrivacyConfig& cfg) {
    bool paths_changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        paths_changed = (cfg_.watch_paths != cfg.watch_paths);
        cfg_ = cfg;
    }
    if (paths_changed && running_.load()) {
        PrivacyConfig copy_cfg;
        NotifyCallback copy_cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            copy_cfg = cfg_;
            copy_cb = notify_cb_;
        }
        start(copy_cfg, copy_cb);
    }
}

bool FolderWatcher::should_watch_filename(const std::wstring& filename,
                                          const std::vector<std::wstring>& patterns) const {
    std::wstring low = to_lower_w(filename);
    if (low.find(L".privacy_tmp") != std::wstring::npos ||
        low.find(L".privacy_backup") != std::wstring::npos ||
        (low.size() > 4 && low.substr(low.size() - 4) == L".tmp")) {
        return false;
    }
    if (!has_supported_image_ext(filename)) return false;
    return match_wildcard_list(filename, patterns);
}

void FolderWatcher::process_candidate(const std::wstring& full_path) {
    PrivacyConfig cfg;
    NotifyCallback cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        cb = notify_cb_;
    }

    if (!cfg.enabled || !cfg.watch_folders) return;
    if (!cfg.strip_metadata && (!cfg.remove_watermark || cfg.watermark_level == WatermarkLevel::MetadataOnly)) {
        return;
    }

    size_t slash = full_path.find_last_of(L"\\/");
    std::wstring filename = (slash == std::wstring::npos) ? full_path : full_path.substr(slash + 1);
    auto patterns = parse_pattern_list(cfg.file_patterns);
    if (!should_watch_filename(filename, patterns)) return;

    uint64_t sz = 0, mt = 0;
    if (!get_file_stat(full_path, sz, mt) || sz == 0) return;

    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = seen_files_.find(to_lower_w(full_path));
        if (it != seen_files_.end()) {
            ULONGLONG dt = GetTickCount64() - it->second.tick;
            if (it->second.size == sz && it->second.mtime == mt && dt < 15000) {
                return;
            }
            if (dt < 1200) {
                return;
            }
        }
    }

    if (!wait_for_file_ready(full_path)) return;

    if (cfg.backup_original) {
        backup_file_if_requested(full_path);
    }

    PurifyResult res;
    if (!purify_file(full_path, full_path, cfg, res)) {
        log_warn("FolderWatcher failed to purify " + wide_to_utf8(full_path) + ": " + res.error);
        return;
    }

    uint64_t new_sz = 0, new_mt = 0;
    get_file_stat(full_path, new_sz, new_mt);
    {
        std::lock_guard<std::mutex> lock(mu_);
        seen_files_[to_lower_w(full_path)] = FileStamp{new_sz, new_mt, GetTickCount64()};
        if (seen_files_.size() > 512) {
            seen_files_.clear();
        }
    }

    cleaned_count_.fetch_add(1);
    log_info("Cleaned saved screenshot: " + wide_to_utf8(full_path) +
             " (" + std::to_string(res.input_bytes) + "B -> " + std::to_string(res.output_bytes) + "B)");
    if (cfg.notify_on_clean && cb) {
        std::wstring msg = L"已自动净化截图文件: " + filename;
        cb(msg);
    }
}

void FolderWatcher::worker_loop() {
    std::string watch_paths_str;
    {
        std::lock_guard<std::mutex> lock(mu_);
        watch_paths_str = cfg_.watch_paths;
    }
    auto dirs = resolve_watch_paths(watch_paths_str);

    std::vector<DirWatchSlot> slots;
    for (const auto& d : dirs) {
        DWORD attrs = GetFileAttributesW(d.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            continue;
        }
        HANDLE h = CreateFileW(
            d.c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            log_warn("Cannot watch directory: " + wide_to_utf8(d));
            continue;
        }
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) {
            CloseHandle(h);
            continue;
        }
        DirWatchSlot slot;
        slot.dir = d;
        slot.hdir = h;
        slot.ov.hEvent = ev;
        slot.buffer.resize(64 * 1024);
        if (issue_watch(slot)) {
            slots.push_back(std::move(slot));
            log_info("Watching screenshot directory: " + wide_to_utf8(d));
        } else {
            CloseHandle(ev);
            CloseHandle(h);
        }
    }

    if (slots.empty()) {
        WaitForSingleObject(stop_event_, INFINITE);
        return;
    }

    std::vector<HANDLE> handles;
    handles.push_back(stop_event_);
    for (auto& s : slots) handles.push_back(s.ov.hEvent);

    while (running_.load()) {
        DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) {
            break;
        }
        if (wait > WAIT_OBJECT_0 && wait < WAIT_OBJECT_0 + handles.size()) {
            size_t idx = static_cast<size_t>(wait - WAIT_OBJECT_0 - 1);
            auto& slot = slots[idx];
            DWORD bytes = 0;
            if (GetOverlappedResult(slot.hdir, &slot.ov, &bytes, FALSE) && bytes > 0) {
                std::vector<std::wstring> candidates;
                size_t offset = 0;
                while (offset < bytes) {
                    const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(slot.buffer.data() + offset);
                    if (fni->Action == FILE_ACTION_ADDED ||
                        fni->Action == FILE_ACTION_MODIFIED ||
                        fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                        std::wstring rel(fni->FileName, fni->FileNameLength / sizeof(wchar_t));
                        std::wstring full = slot.dir + L"\\" + rel;
                        bool dup = false;
                        for (const auto& c : candidates) {
                            if (_wcsicmp(c.c_str(), full.c_str()) == 0) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) candidates.push_back(full);
                    }
                    if (fni->NextEntryOffset == 0) break;
                    offset += fni->NextEntryOffset;
                }
                issue_watch(slot);
                for (const auto& path : candidates) {
                    process_candidate(path);
                }
            } else {
                issue_watch(slot);
            }
        }
    }

    for (auto& s : slots) {
        CancelIo(s.hdir);
        CloseHandle(s.ov.hEvent);
        CloseHandle(s.hdir);
    }
}

} // namespace qqss
