#include "tray_app.h"
#include "launcher.h"
#include "watermark_remover.h"

#include <commdlg.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace qqss {

namespace {

constexpr UINT WM_TRAY_CALLBACK = WM_APP + 101;
constexpr UINT WM_POST_BALLOON = WM_APP + 102;
constexpr UINT_PTR TIMER_CHECK_QQ = 1;

enum MenuId : UINT {
    IDM_STATUS = 1001,
    IDM_TOGGLE_ENABLED = 1002,
    IDM_TOGGLE_WATERMARK = 1003,
    IDM_TOGGLE_METADATA = 1004,
    IDM_LVL_METADATA = 1010,
    IDM_LVL_LIGHT = 1011,
    IDM_LVL_STANDARD = 1012,
    IDM_LVL_STRONG = 1013,
    IDM_TOGGLE_CLIPBOARD = 1020,
    IDM_TOGGLE_FOLDERS = 1021,
    IDM_TOGGLE_NOTIFY = 1022,
    IDM_TOGGLE_BACKUP = 1023,
    IDM_MANUAL_CLEAN = 1030,
    IDM_LAUNCH_QQ = 1031,
    IDM_OPEN_CONFIG = 1032,
    IDM_OPEN_LOG = 1033,
    IDM_EXIT = 1099
};

HICON create_shield_icon(bool active) {
    const int W = 32, H = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = W;
    bi.bV5Height = -H; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hbm_color = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hbm_color || !bits) {
        if (hbm_color) DeleteObject(hbm_color);
        return LoadIconW(nullptr, IDI_SHIELD);
    }

    auto* px = static_cast<uint32_t*>(bits);
    std::memset(px, 0, W * H * sizeof(uint32_t));

    uint32_t border_col = active ? 0xFF0F766EU : 0xFF64748BU;
    uint32_t fill_col = active ? 0xFF14B8A6U : 0xFF94A3B8U;
    uint32_t check_col = 0xFFFFFFFFU;

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            double nx = (x - 15.5) / 12.5; // [-1.24, 1.24]
            double ny = (y - 3.0) / 26.0;  // [0..1] inside shield
            if (ny < 0.0 || ny > 1.0) continue;
            double half_w = (ny < 0.45) ? 1.0 : std::max(0.0, 1.0 - ((ny - 0.45) / 0.55) * 0.92);
            double ax = std::abs(nx);
            if (ax <= half_w) {
                bool is_border = (ax >= half_w - 0.16) || (ny <= 0.10) || (ny >= 0.92);
                px[y * W + x] = is_border ? border_col : fill_col;
            }
        }
    }

    // Draw crisp checkmark inside shield
    auto draw_dot = [&](int cx, int cy) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                int xx = cx + dx, yy = cy + dy;
                if (xx >= 0 && xx < W && yy >= 0 && yy < H) {
                    px[yy * W + xx] = check_col;
                }
            }
        }
    };
    for (int i = 0; i <= 5; ++i) draw_dot(10 + i, 15 + i);
    for (int i = 1; i <= 8; ++i) draw_dot(15 + i, 20 - i);

    HBITMAP hbm_mask = CreateBitmap(W, H, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = hbm_mask;
    ii.hbmColor = hbm_color;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(hbm_mask);
    DeleteObject(hbm_color);
    return icon ? icon : LoadIconW(nullptr, IDI_SHIELD);
}

} // namespace

TrayApp::TrayApp(std::wstring bin_dir, std::wstring config_path, bool guard_only)
    : bin_dir_(std::move(bin_dir)), config_path_(std::move(config_path)), guard_only_(guard_only) {}

TrayApp::~TrayApp() {
    if (manual_worker_.joinable()) manual_worker_.join();
    clipboard_guard_.stop();
    folder_watcher_.stop();
    remove_tray_icon();
    if (qq_process_) {
        CloseHandle(qq_process_);
        qq_process_ = nullptr;
    }
    if (icon_active_) DestroyIcon(icon_active_);
    if (icon_paused_) DestroyIcon(icon_paused_);
}

LRESULT CALLBACK TrayApp::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<TrayApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handle_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayApp::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
        add_tray_icon();
        return 0;
    }
    switch (msg) {
        case WM_CLIPBOARDUPDATE:
            clipboard_guard_.on_clipboard_update();
            return 0;
        case WM_CLIPBOARD_PURIFIED:
            clipboard_guard_.on_purify_result(lp);
            return 0;
        case WM_TRAY_CALLBACK:
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_context_menu();
            } else if (lp == WM_LBUTTONDBLCLK) {
                if (!launch_qqscreenshot(bin_dir_, cfg_.auto_compat_mode, &qq_process_)) {
                    manual_clean_dialog();
                }
            }
            return 0;
        case WM_POST_BALLOON: {
            auto* text_ptr = reinterpret_cast<std::wstring*>(lp);
            if (text_ptr) {
                show_balloon(L"PureShot 隐私保护", *text_ptr);
                delete text_ptr;
            }
            return 0;
        }
        case WM_COMMAND:
            handle_menu_command(LOWORD(wp));
            return 0;
        case WM_TIMER:
            if (wp == TIMER_CHECK_QQ && qq_process_ && cfg_.exit_with_qqscreenshot) {
                DWORD code = WaitForSingleObject(qq_process_, 0);
                if (code == WAIT_OBJECT_0) {
                    log_info("QQScreenShot.exe exited; shutting down guard as configured.");
                    PostQuitMessage(0);
                }
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void TrayApp::create_icons() {
    icon_active_ = create_shield_icon(true);
    icon_paused_ = create_shield_icon(false);
}

void TrayApp::add_tray_icon() {
    std::memset(&nid_, 0, sizeof(nid_));
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = WM_TRAY_CALLBACK;
    nid_.hIcon = cfg_.enabled ? icon_active_ : icon_paused_;
    std::wstring tip = cfg_.enabled
        ? (L"PureShot 隐私保护 [运行中: " + utf8_to_wide(watermark_level_to_string(cfg_.watermark_level)) + L"]")
        : L"PureShot 隐私保护 [已暂停]";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid_);
}

void TrayApp::update_tray_icon() {
    nid_.uFlags = NIF_ICON | NIF_TIP;
    nid_.hIcon = cfg_.enabled ? icon_active_ : icon_paused_;
    std::wstring tip = cfg_.enabled
        ? (L"PureShot 隐私保护 [运行中: " + utf8_to_wide(watermark_level_to_string(cfg_.watermark_level)) + L"]")
        : L"PureShot 隐私保护 [已暂停]";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayApp::remove_tray_icon() {
    if (hwnd_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
    }
}

void TrayApp::show_balloon(const std::wstring& title, const std::wstring& text) {
    nid_.uFlags = NIF_INFO;
    nid_.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcsncpy_s(nid_.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid_.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayApp::reload_and_apply_config() {
    if (!load_privacy_config(config_path_, cfg_)) {
        save_privacy_config(config_path_, cfg_);
    }
    clipboard_guard_.update_config(cfg_);
    folder_watcher_.update_config(cfg_);
    update_tray_icon();
}

void TrayApp::save_current_config() {
    save_privacy_config(config_path_, cfg_);
    clipboard_guard_.update_config(cfg_);
    folder_watcher_.update_config(cfg_);
    update_tray_icon();
}

void TrayApp::show_context_menu() {
    HMENU menu = CreatePopupMenu();
    HMENU lvl_menu = CreatePopupMenu();
    if (!menu || !lvl_menu) {
        if (menu) DestroyMenu(menu);
        if (lvl_menu) DestroyMenu(lvl_menu);
        return;
    }

    std::wstring status_text = std::wstring(cfg_.enabled ? L"隐私保护: 运行中" : L"隐私保护: 已暂停") +
                               L" (剪贴板 " + std::to_wstring(clipboard_guard_.cleaned_count()) +
                               L" | 文件 " + std::to_wstring(folder_watcher_.cleaned_count()) + L")";
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, IDM_STATUS, status_text.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING | (cfg_.enabled ? MF_CHECKED : 0), IDM_TOGGLE_ENABLED, L"启用隐私保护 (总开关)");
    AppendMenuW(menu, MF_STRING | (cfg_.remove_watermark ? MF_CHECKED : 0), IDM_TOGGLE_WATERMARK, L"自动去除隐写/盲水印");
    AppendMenuW(menu, MF_STRING | (cfg_.strip_metadata ? MF_CHECKED : 0), IDM_TOGGLE_METADATA, L"自动去除元数据 (EXIF/PNG块)");

    AppendMenuW(lvl_menu, MF_STRING | (cfg_.watermark_level == WatermarkLevel::MetadataOnly ? MF_CHECKED : 0),
                IDM_LVL_METADATA, L"仅去元数据 (无损)");
    AppendMenuW(lvl_menu, MF_STRING | (cfg_.watermark_level == WatermarkLevel::Light ? MF_CHECKED : 0),
                IDM_LVL_LIGHT, L"轻度 (LSB + 透明通道)");
    AppendMenuW(lvl_menu, MF_STRING | (cfg_.watermark_level == WatermarkLevel::Standard ? MF_CHECKED : 0),
                IDM_LVL_STANDARD, L"标准 (推荐: 盲水印 + 频域)");
    AppendMenuW(lvl_menu, MF_STRING | (cfg_.watermark_level == WatermarkLevel::Strong ? MF_CHECKED : 0),
                IDM_LVL_STRONG, L"强力 (深度频域 + 重采样)");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(lvl_menu), L"水印清理强度");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (cfg_.watch_clipboard ? MF_CHECKED : 0), IDM_TOGGLE_CLIPBOARD, L"实时监控剪贴板截图");
    AppendMenuW(menu, MF_STRING | (cfg_.watch_folders ? MF_CHECKED : 0), IDM_TOGGLE_FOLDERS, L"实时监控截图保存目录");
    AppendMenuW(menu, MF_STRING | (cfg_.notify_on_clean ? MF_CHECKED : 0), IDM_TOGGLE_NOTIFY, L"清理后显示托盘通知");
    AppendMenuW(menu, MF_STRING | (cfg_.backup_original ? MF_CHECKED : 0), IDM_TOGGLE_BACKUP, L"净化前备份原图 (.privacy_backup)");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_MANUAL_CLEAN, L"手动净化图片文件...");
    AppendMenuW(menu, MF_STRING, IDM_LAUNCH_QQ, L"启动 QQScreenShot.exe");
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CONFIG, L"打开配置文件 (config.ini)");
    AppendMenuW(menu, MF_STRING, IDM_OPEN_LOG, L"查看运行日志 (privacy_guard.log)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出隐私保护守护");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayApp::handle_menu_command(UINT id) {
    switch (id) {
        case IDM_TOGGLE_ENABLED:
            cfg_.enabled = !cfg_.enabled;
            save_current_config();
            break;
        case IDM_TOGGLE_WATERMARK:
            cfg_.remove_watermark = !cfg_.remove_watermark;
            save_current_config();
            break;
        case IDM_TOGGLE_METADATA:
            cfg_.strip_metadata = !cfg_.strip_metadata;
            save_current_config();
            break;
        case IDM_LVL_METADATA:
            cfg_.watermark_level = WatermarkLevel::MetadataOnly;
            save_current_config();
            break;
        case IDM_LVL_LIGHT:
            cfg_.watermark_level = WatermarkLevel::Light;
            save_current_config();
            break;
        case IDM_LVL_STANDARD:
            cfg_.watermark_level = WatermarkLevel::Standard;
            save_current_config();
            break;
        case IDM_LVL_STRONG:
            cfg_.watermark_level = WatermarkLevel::Strong;
            save_current_config();
            break;
        case IDM_TOGGLE_CLIPBOARD:
            cfg_.watch_clipboard = !cfg_.watch_clipboard;
            save_current_config();
            break;
        case IDM_TOGGLE_FOLDERS:
            cfg_.watch_folders = !cfg_.watch_folders;
            save_current_config();
            break;
        case IDM_TOGGLE_NOTIFY:
            cfg_.notify_on_clean = !cfg_.notify_on_clean;
            save_current_config();
            break;
        case IDM_TOGGLE_BACKUP:
            cfg_.backup_original = !cfg_.backup_original;
            save_current_config();
            break;
        case IDM_MANUAL_CLEAN:
            manual_clean_dialog();
            break;
        case IDM_LAUNCH_QQ:
            if (!launch_qqscreenshot(bin_dir_, cfg_.auto_compat_mode, &qq_process_)) {
                MessageBoxW(hwnd_,
                            L"未找到 Bin\\QQScreenShot.exe。\n请先运行 scripts\\DownloadBinaries.ps1 下载原版二进制文件，或将 QQScreenShot.exe 放入 Bin 目录。",
                            L"PureShot 隐私保护", MB_OK | MB_ICONINFORMATION);
            }
            break;
        case IDM_OPEN_CONFIG:
            ShellExecuteW(hwnd_, L"open", config_path_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDM_OPEN_LOG: {
            std::wstring lp = get_log_file_path();
            if (!lp.empty()) {
                ShellExecuteW(hwnd_, L"open", lp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        }
        case IDM_EXIT:
            PostQuitMessage(0);
            break;
    }
}

void TrayApp::manual_clean_dialog() {
    std::vector<wchar_t> buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.webp)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrTitle = L"选择要去除水印与元数据的图片";
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (!GetOpenFileNameW(&ofn)) return;

    std::vector<std::wstring> files;
    const wchar_t* p = buf.data();
    std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        files.push_back(first);
    } else {
        while (*p != L'\0') {
            std::wstring name = p;
            files.push_back(first + L"\\" + name);
            p += name.size() + 1;
        }
    }

    if (manual_busy_.exchange(true)) {
        show_balloon(L"PureShot 隐私保护", L"上一批手动净化仍在进行中，请稍候。");
        return;
    }
    if (manual_worker_.joinable()) manual_worker_.join();

    // Run on a worker so the tray stays responsive while large batches are processed.
    PrivacyConfig cfg = cfg_;
    HWND hwnd = hwnd_;
    manual_worker_ = std::thread([this, files, cfg, hwnd]() {
        int ok_count = 0;
        int fail_count = 0;
        for (const auto& f : files) {
            PurifyResult res;
            if (purify_file(f, f, cfg, res)) {
                ++ok_count;
            } else {
                ++fail_count;
                log_warn("Manual clean failed for " + wide_to_utf8(file_name_of(f)) + ": " + res.error);
            }
        }
        std::wstring summary = L"手动净化完成：成功 " + std::to_wstring(ok_count) + L" 个";
        if (fail_count > 0) summary += L"，失败 " + std::to_wstring(fail_count) + L" 个";
        PostMessageW(hwnd, WM_POST_BALLOON, 0, reinterpret_cast<LPARAM>(new std::wstring(summary)));
        manual_busy_.store(false);
    });
}

int TrayApp::run() {
    reload_and_apply_config();
    create_icons();

    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TrayApp::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PureShotGuardWindowClass";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"PureShotGuard",
                            WS_OVERLAPPEDWINDOW, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
    if (!hwnd_) {
        log_error("CreateWindowExW failed.");
        return 1;
    }

    add_tray_icon();

    auto notify_fn = [this](const std::wstring& msg) {
        if (hwnd_) {
            PostMessageW(hwnd_, WM_POST_BALLOON, 0, reinterpret_cast<LPARAM>(new std::wstring(msg)));
        }
    };

    clipboard_guard_.start(hwnd_, cfg_, notify_fn);
    folder_watcher_.start(cfg_, notify_fn);

    if (!guard_only_ && cfg_.launch_qqscreenshot) {
        launch_qqscreenshot(bin_dir_, cfg_.auto_compat_mode, &qq_process_);
    }

    SetTimer(hwnd_, TIMER_CHECK_QQ, 1500, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(hwnd_, TIMER_CHECK_QQ);
    return static_cast<int>(msg.wParam);
}

} // namespace qqss
