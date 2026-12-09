#pragma once

#include <string>
#include <vector>

namespace qqss {

enum class WatermarkLevel {
    MetadataOnly = 0,
    Light = 1,
    Standard = 2,
    Strong = 3
};

struct PrivacyConfig {
    bool enabled = true;
    bool strip_metadata = true;
    bool remove_watermark = true;
    WatermarkLevel watermark_level = WatermarkLevel::Standard;
    bool watch_clipboard = true;
    std::string clipboard_scope = "all"; // "all" or "qqscreenshot"
    bool clipboard_skip_rich = true;      // leave images that come with text/HTML/files/Office data alone
    bool watch_folders = true;
    std::string watch_paths = "%DESKTOP%;%PICTURES%;%DOWNLOADS%";
    std::string file_patterns = "ScreenShot*;QQ截图*;QQ图片*";
    bool notify_on_clean = true;
    bool backup_original = false;
    bool auto_compat_mode = true;
    bool launch_qqscreenshot = true;
    bool exit_with_qqscreenshot = true;
    bool allow_micro_crop = true;
    bool keep_color_profile = true;       // metadata-only mode: keep colour-only data (sRGB/gAMA/cHRM/ICC)
};

std::string watermark_level_to_string(WatermarkLevel level);
WatermarkLevel watermark_level_from_string(const std::string& s);

std::wstring utf8_to_wide(const std::string& utf8);
std::string wide_to_utf8(const std::wstring& wide);

bool load_privacy_config(const std::wstring& ini_path, PrivacyConfig& out);
bool save_privacy_config(const std::wstring& ini_path, const PrivacyConfig& cfg);

std::vector<std::wstring> resolve_watch_paths(const std::string& watch_paths_utf8);
std::vector<std::wstring> parse_pattern_list(const std::string& patterns_utf8);
bool match_wildcard_ci(const std::wstring& text, const std::wstring& pattern);
bool match_wildcard_list(const std::wstring& filename, const std::vector<std::wstring>& patterns);

std::wstring get_executable_dir();
std::wstring file_name_of(const std::wstring& path);
// Per-user data directory (%LOCALAPPDATA%\PureShot), created on demand. Empty on failure.
std::wstring get_user_data_dir();
// Returns `preferred_dirile_name` when that directory is writable, otherwise the same file name
// inside get_user_data_dir() (e.g. when installed under Program Files).
std::wstring resolve_writable_path(const std::wstring& preferred_dir, const std::wstring& file_name);
void set_log_file_path(const std::wstring& log_path);
std::wstring get_log_file_path();
void log_info(const std::string& msg);
void log_warn(const std::string& msg);
void log_error(const std::string& msg);

} // namespace qqss
