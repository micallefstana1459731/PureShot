#pragma once

#include <string>
#include <vector>

namespace qqss {

// One clipboard format as reported by GetUpdatedClipboardFormats / GetClipboardFormatNameW.
// `name` is empty for predefined CF_* formats.
struct ClipFormatInfo {
    unsigned id = 0;
    std::wstring name;
};

enum class ClipboardDecision {
    NoImage,          // nothing image-like on the clipboard
    SkipExcluded,     // source asked monitors to ignore it (password managers, clipboard tools)
    SkipRichContent,  // image is only a rendering of a richer copy (Excel cells, web page, files, ...)
    Process           // a plain screenshot-style image: safe to purify and replace
};

// Pure decision function (no Win32 calls) so it can be unit tested.
// skip_rich_content=false disables the rich-content guard for screenshot tools that also put text on the clipboard.
ClipboardDecision classify_clipboard(const std::vector<ClipFormatInfo>& formats, bool skip_rich_content = true);

const char* clipboard_decision_to_string(ClipboardDecision d);

} // namespace qqss
