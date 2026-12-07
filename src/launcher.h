#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace qqss {

bool ensure_compat_mode(const std::wstring& exe_path);
bool is_process_running(const std::wstring& exe_name);
bool launch_qqscreenshot(const std::wstring& bin_dir, bool auto_compat, HANDLE* out_process = nullptr);

} // namespace qqss
