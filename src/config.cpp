#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>

namespace qqss {

namespace {

std::mutex g_log_mutex;
std::wstring g_log_path;
constexpr long long kLogRotateBytes = 1024 * 1024; // keep privacy_guard.log + one .1 generation

std::string trim_ascii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool parse_bool_str(const std::string& val, bool fallback) {
    std::string l = to_lower_ascii(trim_ascii(val));
    if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
    if (l == "0" || l == "false" || l == "no" || l == "off") return false;
    return fallback;
}

std::wstring get_known_folder_path(REFKNOWNFOLDERID fid) {
    PWSTR raw = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(fid, 0, nullptr, &raw)) && raw) {
        result = raw;
        CoTaskMemFree(raw);
    }
    return result;
}

std::wstring replace_all_ci(std::wstring str, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return str;
    std::wstring lower_str = str;
    std::wstring lower_from = from;
    CharLowerBuffW(&lower_str[0], static_cast<DWORD>(lower_str.size()));
    CharLowerBuffW(&lower_from[0], static_cast<DWORD>(lower_from.size()));

    size_t pos = 0;
    while ((pos = lower_str.find(lower_from, pos)) != std::wstring::npos) {
        str.replace(pos, from.size(), to);
        lower_str.replace(pos, from.size(), to);
        pos += to.size();
    }
    return str;
}

void write_log_line(const char* level, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_path.empty()) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char ts[64];
    std::snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(g_log_path.c_str(), GetFileExInfoStandard, &fad)) {
        long long sz = (static_cast<long long>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        if (sz >= kLogRotateBytes) {
            std::wstring old_path = g_log_path + L".1";
            MoveFileExW(g_log_path.c_str(), old_path.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }

    FILE* fp = _wfopen(g_log_path.c_str(), L"ab");
    if (!fp) return;
    std::fprintf(fp, "[%s] [%s] %s\r\n", ts, level, msg.c_str());
    std::fclose(fp);
}

bool read_file_text_utf8(const std::wstring& path, std::string& out) {
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz < 0) {
        std::fclose(fp);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        size_t n = std::fread(&out[0], 1, static_cast<size_t>(sz), fp);
        out.resize(n);
    }
    std::fclose(fp);
    if (out.size() >= 3 &&
        static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool write_file_text_utf8(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".tmp";
    FILE* fp = _wfopen(tmp.c_str(), L"wb");
    if (!fp) return false;
    size_t written = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), fp);
    std::fclose(fp);
    if (written != data.size()) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> build_privacy_section_lines(const PrivacyConfig& cfg) {
    std::vector<std::string> lines;
    lines.push_back("[Privacy]");
    lines.push_back(";隐私保护总开关(1=开启, 0=关闭)");
    lines.push_back(std::string("Enabled=") + (cfg.enabled ? "1" : "0"));
    lines.push_back(";自动去除图片元数据(EXIF/XMP/IPTC/ICC/PNG文本块/文件尾部附加数据)");
    lines.push_back(std::string("StripMetadata=") + (cfg.strip_metadata ? "1" : "0"));
    lines.push_back(";自动去除隐写水印与屏幕盲水印");
    lines.push_back(std::string("RemoveWatermark=") + (cfg.remove_watermark ? "1" : "0"));
    lines.push_back(";水印清理强度: metadata(仅去元数据) / light(轻度LSB+透明通道) / standard(推荐,4:4:4边缘保护去盲水印) / strong(强力4:4:4深度频域+非对称网格错位)");
    lines.push_back("WatermarkLevel=" + watermark_level_to_string(cfg.watermark_level));
    lines.push_back(";实时监控剪贴板截图并自动净化(1=开启, 0=关闭)");
    lines.push_back(std::string("WatchClipboard=") + (cfg.watch_clipboard ? "1" : "0"));
    lines.push_back(";剪贴板净化范围: all(所有剪贴板截图) / qqscreenshot(仅QQScreenShot运行期间)");
    lines.push_back("ClipboardScope=" + (cfg.clipboard_scope == "qqscreenshot" ? std::string("qqscreenshot") : std::string("all")));
    lines.push_back(";剪贴板里同时有文字/网页/文件/Office数据时不处理图片, 避免复制Excel单元格或网页内容被替换成图片(1=开启, 0=关闭)");
    lines.push_back(std::string("ClipboardSkipRichContent=") + (cfg.clipboard_skip_rich ? "1" : "0"));
    lines.push_back(";实时监控常见保存目录并自动净化新保存的截图文件(1=开启, 0=关闭)");
    lines.push_back(std::string("WatchFolders=") + (cfg.watch_folders ? "1" : "0"));
    lines.push_back(";监控目录列表(分号分隔, 支持 %DESKTOP%, %PICTURES%, %DOWNLOADS% 及环境变量)");
    lines.push_back("WatchPaths=" + cfg.watch_paths);
    lines.push_back(";自动净化的文件名通配符(分号分隔, 不区分大小写)");
    lines.push_back("FilePatterns=" + cfg.file_patterns);
    lines.push_back(";清理完成后显示托盘提示(1=开启, 0=关闭)");
    lines.push_back(std::string("NotifyOnClean=") + (cfg.notify_on_clean ? "1" : "0"));
    lines.push_back(";净化文件前备份原图到同目录 .privacy_backup 文件夹(1=开启, 0=关闭)");
    lines.push_back(std::string("BackupOriginal=") + (cfg.backup_original ? "1" : "0"));
    lines.push_back(";自动为 Bin\\QQScreenShot.exe 配置 Windows 兼容模式以防止多线程闪退");
    lines.push_back(std::string("AutoCompatMode=") + (cfg.auto_compat_mode ? "1" : "0"));
    lines.push_back(";启动保护守护时自动启动 QQScreenShot.exe");
    lines.push_back(std::string("LaunchQQScreenShot=") + (cfg.launch_qqscreenshot ? "1" : "0"));
    lines.push_back(";QQScreenShot.exe 退出时是否同时退出保护守护(仅当由本守护拉起时生效)");
    lines.push_back(std::string("ExitWithQQScreenShot=") + (cfg.exit_with_qqscreenshot ? "1" : "0"));
    lines.push_back(";Standard/Strong模式下允许裁切1~2像素边缘以破坏固定网格水印(1=允许, 0=严格保持原分辨率)");
    lines.push_back(std::string("AllowMicroCrop=") + (cfg.allow_micro_crop ? "1" : "0"));
    lines.push_back(";仅去元数据(metadata)模式下保留纯色彩信息(sRGB/gAMA/cHRM/ICC), 避免广色域截图偏色; 0=连色彩配置一并删除(1=保留, 0=删除)");
    lines.push_back(std::string("KeepColorProfile=") + (cfg.keep_color_profile ? "1" : "0"));
    return lines;
}

} // namespace

std::string watermark_level_to_string(WatermarkLevel level) {
    switch (level) {
        case WatermarkLevel::MetadataOnly: return "metadata";
        case WatermarkLevel::Light: return "light";
        case WatermarkLevel::Standard: return "standard";
        case WatermarkLevel::Strong: return "strong";
    }
    return "standard";
}

WatermarkLevel watermark_level_from_string(const std::string& s) {
    std::string l = to_lower_ascii(trim_ascii(s));
    if (l == "metadata" || l == "meta" || l == "none" || l == "0") return WatermarkLevel::MetadataOnly;
    if (l == "light" || l == "low" || l == "1") return WatermarkLevel::Light;
    if (l == "strong" || l == "high" || l == "3") return WatermarkLevel::Strong;
    return WatermarkLevel::Standard;
}

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        needed = MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (needed <= 0) return {};
        std::wstring w(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], needed);
        return w;
    }
    std::wstring w(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &w[0], needed);
    return w;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string u(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &u[0], needed, nullptr, nullptr);
    return u;
}

bool load_privacy_config(const std::wstring& ini_path, PrivacyConfig& out) {
    out = PrivacyConfig{};
    std::string content;
    if (!read_file_text_utf8(ini_path, content)) {
        return false;
    }

    std::istringstream iss(content);
    std::string line;
    bool in_privacy = false;
    while (std::getline(iss, line)) {
        std::string t = trim_ascii(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            std::string sec = to_lower_ascii(trim_ascii(t.substr(1, t.size() - 2)));
            in_privacy = (sec == "privacy");
            continue;
        }
        if (!in_privacy) continue;

        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = to_lower_ascii(trim_ascii(t.substr(0, eq)));
        std::string val = trim_ascii(t.substr(eq + 1));

        if (key == "enabled") out.enabled = parse_bool_str(val, out.enabled);
        else if (key == "stripmetadata") out.strip_metadata = parse_bool_str(val, out.strip_metadata);
        else if (key == "removewatermark") out.remove_watermark = parse_bool_str(val, out.remove_watermark);
        else if (key == "watermarklevel") out.watermark_level = watermark_level_from_string(val);
        else if (key == "watchclipboard") out.watch_clipboard = parse_bool_str(val, out.watch_clipboard);
        else if (key == "clipboardscope") {
            std::string s = to_lower_ascii(val);
            out.clipboard_scope = (s == "qqscreenshot") ? "qqscreenshot" : "all";
        }
        else if (key == "clipboardskiprichcontent") out.clipboard_skip_rich = parse_bool_str(val, out.clipboard_skip_rich);
        else if (key == "watchfolders") out.watch_folders = parse_bool_str(val, out.watch_folders);
        else if (key == "watchpaths") out.watch_paths = val;
        else if (key == "filepatterns") out.file_patterns = val;
        else if (key == "notifyonclean") out.notify_on_clean = parse_bool_str(val, out.notify_on_clean);
        else if (key == "backuporiginal") out.backup_original = parse_bool_str(val, out.backup_original);
        else if (key == "autocompatmode") out.auto_compat_mode = parse_bool_str(val, out.auto_compat_mode);
        else if (key == "launchqqscreenshot") out.launch_qqscreenshot = parse_bool_str(val, out.launch_qqscreenshot);
        else if (key == "exitwithqqscreenshot") out.exit_with_qqscreenshot = parse_bool_str(val, out.exit_with_qqscreenshot);
        else if (key == "allowmicrocrop") out.allow_micro_crop = parse_bool_str(val, out.allow_micro_crop);
        else if (key == "keepcolorprofile") out.keep_color_profile = parse_bool_str(val, out.keep_color_profile);
    }
    return true;
}

bool save_privacy_config(const std::wstring& ini_path, const PrivacyConfig& cfg) {
    std::string existing;
    std::vector<std::string> preserved_lines;
    bool has_existing = read_file_text_utf8(ini_path, existing);

    if (has_existing) {
        std::istringstream iss(existing);
        std::string line;
        bool in_privacy = false;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string t = trim_ascii(line);
            if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
                std::string sec = to_lower_ascii(trim_ascii(t.substr(1, t.size() - 2)));
                if (sec == "privacy") {
                    in_privacy = true;
                    continue;
                } else {
                    in_privacy = false;
                }
            }
            if (!in_privacy) {
                preserved_lines.push_back(line);
            }
        }
        while (!preserved_lines.empty() && preserved_lines.back().empty()) {
            preserved_lines.pop_back();
        }
    }

    std::vector<std::string> privacy_lines = build_privacy_section_lines(cfg);
    std::string out;
    for (const auto& l : preserved_lines) {
        out += l;
        out += "\r\n";
    }
    if (!preserved_lines.empty()) {
        out += "\r\n";
    }
    for (size_t i = 0; i < privacy_lines.size(); ++i) {
        out += privacy_lines[i];
        if (i + 1 < privacy_lines.size()) {
            out += "\r\n";
        }
    }
    out += "\r\n";
    return write_file_text_utf8(ini_path, out);
}

std::vector<std::wstring> resolve_watch_paths(const std::string& watch_paths_utf8) {
    std::wstring desktop = get_known_folder_path(FOLDERID_Desktop);
    std::wstring pictures = get_known_folder_path(FOLDERID_Pictures);
    std::wstring downloads = get_known_folder_path(FOLDERID_Downloads);

    std::wstring wide_all = utf8_to_wide(watch_paths_utf8);
    std::vector<std::wstring> results;
    size_t start = 0;
    while (start <= wide_all.size()) {
        size_t semi = wide_all.find(L';', start);
        std::wstring item = (semi == std::wstring::npos)
            ? wide_all.substr(start)
            : wide_all.substr(start, semi - start);

        // Trim whitespace
        while (!item.empty() && (item.front() == L' ' || item.front() == L'\t')) item.erase(item.begin());
        while (!item.empty() && (item.back() == L' ' || item.back() == L'\t')) item.pop_back();

        if (!item.empty()) {
            if (!desktop.empty()) item = replace_all_ci(item, L"%DESKTOP%", desktop);
            if (!pictures.empty()) item = replace_all_ci(item, L"%PICTURES%", pictures);
            if (!downloads.empty()) item = replace_all_ci(item, L"%DOWNLOADS%", downloads);

            wchar_t expanded[4096]{};
            DWORD n = ExpandEnvironmentStringsW(item.c_str(), expanded, 4096);
            std::wstring final_path = (n > 0 && n < 4096) ? std::wstring(expanded) : item;

            while (final_path.size() > 3 && (final_path.back() == L'\\' || final_path.back() == L'/')) {
                final_path.pop_back();
            }

            bool duplicate = false;
            for (const auto& r : results) {
                if (_wcsicmp(r.c_str(), final_path.c_str()) == 0) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate && !final_path.empty()) {
                results.push_back(final_path);
            }
        }

        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }
    return results;
}

std::vector<std::wstring> parse_pattern_list(const std::string& patterns_utf8) {
    std::wstring wide_all = utf8_to_wide(patterns_utf8);
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= wide_all.size()) {
        size_t semi = wide_all.find(L';', start);
        std::wstring item = (semi == std::wstring::npos)
            ? wide_all.substr(start)
            : wide_all.substr(start, semi - start);
        while (!item.empty() && (item.front() == L' ' || item.front() == L'\t')) item.erase(item.begin());
        while (!item.empty() && (item.back() == L' ' || item.back() == L'\t')) item.pop_back();
        if (!item.empty()) out.push_back(item);
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }
    return out;
}

bool match_wildcard_ci(const std::wstring& text, const std::wstring& pattern) {
    size_t ti = 0, pi = 0, star = std::wstring::npos, match = 0;
    while (ti < text.size()) {
        if (pi < pattern.size()) {
            wchar_t pc = pattern[pi];
            wchar_t tc = text[ti];
            wchar_t pl = static_cast<wchar_t>(reinterpret_cast<uintptr_t>(CharLowerW(reinterpret_cast<LPWSTR>(static_cast<uintptr_t>(pc)))));
            wchar_t tl = static_cast<wchar_t>(reinterpret_cast<uintptr_t>(CharLowerW(reinterpret_cast<LPWSTR>(static_cast<uintptr_t>(tc)))));
            if (pc == L'?' || pl == tl) {
                ++ti;
                ++pi;
                continue;
            }
            if (pc == L'*') {
                star = pi++;
                match = ti;
                continue;
            }
        }
        if (star != std::wstring::npos) {
            pi = star + 1;
            ti = ++match;
            continue;
        }
        return false;
    }
    while (pi < pattern.size() && pattern[pi] == L'*') ++pi;
    return pi == pattern.size();
}

bool match_wildcard_list(const std::wstring& filename, const std::vector<std::wstring>& patterns) {
    if (patterns.empty()) return true;
    for (const auto& p : patterns) {
        if (match_wildcard_ci(filename, p)) return true;
    }
    return false;
}

std::wstring get_executable_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    std::wstring path(buf, len);
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

std::wstring file_name_of(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? path : path.substr(slash + 1);
}

std::wstring get_user_data_dir() {
    std::wstring base = get_known_folder_path(FOLDERID_LocalAppData);
    if (base.empty()) return {};
    std::wstring dir = base + L"\\PureShot";
    CreateDirectoryW(dir.c_str(), nullptr);
    DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return {};
    return dir;
}

std::wstring resolve_writable_path(const std::wstring& preferred_dir, const std::wstring& file_name) {
    std::wstring preferred = preferred_dir + L"\\" + file_name;
    HANDLE h = CreateFileW(preferred.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return preferred;
    }
    std::wstring fallback_dir = get_user_data_dir();
    return fallback_dir.empty() ? preferred : (fallback_dir + L"\\" + file_name);
}

void set_log_file_path(const std::wstring& log_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_log_path = log_path;
}

std::wstring get_log_file_path() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_log_path;
}

void log_info(const std::string& msg) {
    write_log_line("INFO", msg);
}

void log_warn(const std::string& msg) {
    write_log_line("WARN", msg);
}

void log_error(const std::string& msg) {
    write_log_line("ERROR", msg);
}

} // namespace qqss
