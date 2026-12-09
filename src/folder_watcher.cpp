#include "folder_watcher.h"
#include "image_buffer.h"
#include "watermark_remover.h"

#include <algorithm>
#include <cstdio>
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

constexpr size_t kMaxKnownOutputs = 8192;

bool hash_file(const std::wstring& path, uint64_t& out_hash) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (1LL << 31);
    std::vector<uint8_t> buf;
    if (ok) {
        buf.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got == buf.size();
    }
    CloseHandle(h);
    if (ok) out_hash = fnv1a64(buf.data(), buf.size());
    return ok;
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

bool FolderWatcher::is_known_output(uint64_t hash) {
    std::lock_guard<std::mutex> lock(mu_);
    return known_outputs_.count(hash) != 0;
}

void FolderWatcher::remember_output(uint64_t hash) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!known_outputs_.insert(hash).second) return;
    known_order_.push_back(hash);
    while (known_order_.size() > kMaxKnownOutputs) {
        known_outputs_.erase(known_order_.front());
        known_order_.pop_front();
    }
    save_known_outputs_locked();
}

void FolderWatcher::load_known_outputs() {
    std::lock_guard<std::mutex> lock(mu_);
    if (known_loaded_) return;
    known_loaded_ = true;
    std::wstring dir = get_user_data_dir();
    if (dir.empty()) return;
    known_store_path_ = dir + L"\\cleaned_hashes.bin";
    FILE* fp = _wfopen(known_store_path_.c_str(), L"rb");
    if (!fp) return;
    uint64_t h = 0;
    while (std::fread(&h, sizeof(h), 1, fp) == 1) {
        if (known_outputs_.insert(h).second) known_order_.push_back(h);
    }
    std::fclose(fp);
    while (known_order_.size() > kMaxKnownOutputs) {
        known_outputs_.erase(known_order_.front());
        known_order_.pop_front();
    }
}

void FolderWatcher::save_known_outputs_locked() {
    if (known_store_path_.empty()) return;
    std::wstring tmp = known_store_path_ + L".tmp";
    FILE* fp = _wfopen(tmp.c_str(), L"wb");
    if (!fp) return;
    for (uint64_t h : known_order_) std::fwrite(&h, sizeof(h), 1, fp);
    std::fclose(fp);
    MoveFileExW(tmp.c_str(), known_store_path_.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool FolderWatcher::start(const PrivacyConfig& cfg, NotifyCallback cb) {
    stop();
    load_known_outputs();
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

    std::wstring filename = file_name_of(full_path);
    auto patterns = parse_pattern_list(cfg.file_patterns);
    if (!should_watch_filename(filename, patterns)) return;

    DWORD attrs = GetFileAttributesW(full_path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return;

    if (!wait_for_file_ready(full_path)) return;

    uint64_t content_hash = 0;
    if (!hash_file(full_path, content_hash)) return;
    if (is_known_output(content_hash)) return; // our own output (or an identical rewrite of it)

    if (cfg.backup_original) {
        backup_file_if_requested(full_path);
    }

    PurifyResult res;
    if (!purify_file(full_path, full_path, cfg, res)) {
        // Log only the file name: full paths can reveal user names and folder structure.
        log_warn("FolderWatcher failed to purify " + wide_to_utf8(filename) + ": " + res.error);
        return;
    }
    remember_output(res.output_hash);

    cleaned_count_.fetch_add(1);
    log_info("Cleaned saved screenshot: " + wide_to_utf8(filename) +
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
