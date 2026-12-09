#pragma once

#include "clipboard_guard.h"
#include "config.h"
#include "folder_watcher.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <string>
#include <thread>

namespace qqss {

class TrayApp {
public:
    TrayApp(std::wstring bin_dir, std::wstring config_path, bool guard_only);
    ~TrayApp();

    int run();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    void create_icons();
    void add_tray_icon();
    void update_tray_icon();
    void remove_tray_icon();
    void show_balloon(const std::wstring& title, const std::wstring& text);
    void show_context_menu();
    void handle_menu_command(UINT id);
    void manual_clean_dialog();
    void reload_and_apply_config();
    void save_current_config();

    std::wstring bin_dir_;
    std::wstring config_path_;
    bool guard_only_ = false;

    HWND hwnd_ = nullptr;
    HICON icon_active_ = nullptr;
    HICON icon_paused_ = nullptr;
    NOTIFYICONDATAW nid_{};
    UINT taskbar_created_msg_ = 0;

    PrivacyConfig cfg_;
    ClipboardGuard clipboard_guard_;
    FolderWatcher folder_watcher_;
    HANDLE qq_process_ = nullptr;
    std::thread manual_worker_;
    std::atomic<bool> manual_busy_{false};
};

} // namespace qqss
