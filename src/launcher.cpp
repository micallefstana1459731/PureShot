#include "launcher.h"
#include "config.h"

#include <tlhelp32.h>

namespace qqss {

bool ensure_compat_mode(const std::wstring& exe_path) {
    if (exe_path.empty()) return false;

    HKEY hkey = nullptr;
    const wchar_t* subkey = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, nullptr, 0,
                              KEY_READ | KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS || !hkey) {
        return false;
    }

    wchar_t existing[512]{};
    DWORD type = 0;
    DWORD cb = sizeof(existing);
    if (RegQueryValueExW(hkey, exe_path.c_str(), nullptr, &type,
                         reinterpret_cast<LPBYTE>(existing), &cb) == ERROR_SUCCESS &&
        type == REG_SZ && existing[0] != L'\0') {
        RegCloseKey(hkey);
        return true;
    }

    const wchar_t* val = L"~ WIN8RTM";
    rc = RegSetValueExW(hkey, exe_path.c_str(), 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(val),
                        static_cast<DWORD>((wcslen(val) + 1) * sizeof(wchar_t)));
    RegCloseKey(hkey);
    if (rc == ERROR_SUCCESS) {
        log_info("Configured WIN8RTM compatibility layer for: " + wide_to_utf8(exe_path));
        return true;
    }
    return false;
}

bool is_process_running(const std::wstring& exe_name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exe_name.c_str()) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool launch_qqscreenshot(const std::wstring& bin_dir, bool auto_compat, HANDLE* out_process) {
    std::wstring exe_path = bin_dir + L"\\QQScreenShot.exe";
    DWORD attrs = GetFileAttributesW(exe_path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        log_warn("QQScreenShot.exe not found at: " + wide_to_utf8(exe_path));
        return false;
    }

    if (auto_compat) {
        ensure_compat_mode(exe_path);
    }

    if (is_process_running(L"QQScreenShot.exe")) {
        log_info("QQScreenShot.exe is already running; skipping duplicate launch.");
        return true;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe_path + L"\"";
    if (!CreateProcessW(exe_path.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                        0, nullptr, bin_dir.c_str(), &si, &pi)) {
        log_error("Failed to launch QQScreenShot.exe, err=" + std::to_string(GetLastError()));
        return false;
    }

    CloseHandle(pi.hThread);
    if (out_process) {
        *out_process = pi.hProcess;
    } else {
        CloseHandle(pi.hProcess);
    }
    log_info("Launched QQScreenShot.exe (PID " + std::to_string(pi.dwProcessId) + ")");
    return true;
}

} // namespace qqss
