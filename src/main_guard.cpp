#include "config.h"
#include "gdiplus_codec.h"
#include "tray_app.h"
#include "watermark_remover.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#include <string>
#include <vector>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    qqss::GdiplusScope gdip;

    std::wstring bin_dir = qqss::get_executable_dir();
    std::wstring config_path = bin_dir + L"\\config.ini";
    // Falls back to %LOCALAPPDATA%\PureShot when the install directory is read-only (e.g. Program Files).
    std::wstring log_path = qqss::resolve_writable_path(bin_dir, L"privacy_guard.log");
    qqss::set_log_file_path(log_path);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool guard_only = false;
    std::vector<std::wstring> drop_files;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--guard-only" || arg == L"-g") {
            guard_only = true;
        } else if (arg.rfind(L"--config=", 0) == 0) {
            config_path = arg.substr(9);
        } else if (!arg.empty() && arg[0] != L'-') {
            DWORD attrs = GetFileAttributesW(arg.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                drop_files.push_back(arg);
            }
        }
    }
    if (argv) LocalFree(argv);

    // Drag-and-drop mode: clean dropped image files immediately and exit
    if (!drop_files.empty()) {
        qqss::PrivacyConfig cfg;
        qqss::load_privacy_config(config_path, cfg);
        int ok = 0, fail = 0;
        for (const auto& f : drop_files) {
            qqss::PurifyResult res;
            if (qqss::purify_file(f, f, cfg, res)) {
                ++ok;
            } else {
                ++fail;
            }
        }
        std::wstring msg = L"已完成图片隐私净化（去除隐写水印与元数据）：\n成功: " +
                           std::to_wstring(ok) + L" 个\n失败: " + std::to_wstring(fail) + L" 个";
        MessageBoxW(nullptr, msg.c_str(), L"PureShot 隐私保护", MB_OK | MB_ICONINFORMATION);
        CoUninitialize();
        return fail == 0 ? 0 : 1;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\PureShotGuard_SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        CoUninitialize();
        return 0;
    }

    qqss::log_info("PureShotGuard starting...");
    qqss::TrayApp app(bin_dir, config_path, guard_only);
    int rc = app.run();
    qqss::log_info("PureShotGuard exiting cleanly.");

    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return rc;
}
