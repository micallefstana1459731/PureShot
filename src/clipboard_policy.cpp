#include "clipboard_policy.h"

#include <cwctype>

namespace qqss {

namespace {

// Predefined clipboard format ids (winuser.h), duplicated here to keep this file Win32-free.
constexpr unsigned kCF_TEXT = 1;
constexpr unsigned kCF_BITMAP = 2;
constexpr unsigned kCF_OEMTEXT = 7;
constexpr unsigned kCF_DIB = 8;
constexpr unsigned kCF_UNICODETEXT = 13;
constexpr unsigned kCF_HDROP = 15;
constexpr unsigned kCF_DIBV5 = 17;

bool iequals(const std::wstring& a, const wchar_t* b) {
    size_t i = 0;
    for (; i < a.size() && b[i] != L'\0'; ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return i == a.size() && b[i] == L'\0';
}

bool name_in(const std::wstring& name, const wchar_t* const* list) {
    for (size_t i = 0; list[i] != nullptr; ++i) {
        if (iequals(name, list[i])) return true;
    }
    return false;
}

const wchar_t* const kImageNames[] = {L"PNG", L"image/png", nullptr};

// Sources set these to tell clipboard monitors / history to leave the content alone.
const wchar_t* const kExcludedNames[] = {
    L"ExcludeClipboardContentFromMonitorProcessing",
    L"Clipboard Viewer Ignore",
    nullptr};

// Formats that mean "this image is just one rendering of a richer copy".
// Replacing the clipboard would silently destroy the real payload (cells, HTML, files, document objects).
const wchar_t* const kRichNames[] = {
    L"HTML Format",
    L"text/html",
    L"text/plain",
    L"Rich Text Format",
    L"Rich Text Format Without Objects",
    L"RTF As Text",
    L"FileGroupDescriptorW",
    L"FileGroupDescriptor",
    L"FileNameW",
    L"FileName",
    L"Shell IDList Array",
    L"UniformResourceLocatorW",
    L"UniformResourceLocator",
    L"Csv",
    L"XML Spreadsheet",
    L"Biff5",
    L"Biff8",
    L"Biff12",
    L"Embed Source",
    L"Embedded Object",
    L"Object Descriptor",
    L"Link Source",
    L"Link Source Descriptor",
    L"Art::GVML ClipFormat",
    L"PowerPoint 12.0 Internal Shapes",
    L"MSDEVColumnSelect",
    L"VisualStudioEditorOperationsLineCutCopyClipboardTag",
    nullptr};

} // namespace

ClipboardDecision classify_clipboard(const std::vector<ClipFormatInfo>& formats, bool skip_rich_content) {
    bool has_image = false;
    bool has_rich = false;
    for (const auto& f : formats) {
        if (!f.name.empty()) {
            if (name_in(f.name, kExcludedNames)) return ClipboardDecision::SkipExcluded;
            if (name_in(f.name, kImageNames)) has_image = true;
            if (name_in(f.name, kRichNames)) has_rich = true;
            continue;
        }
        switch (f.id) {
            case kCF_BITMAP:
            case kCF_DIB:
            case kCF_DIBV5:
                has_image = true;
                break;
            case kCF_TEXT:
            case kCF_OEMTEXT:
            case kCF_UNICODETEXT:
            case kCF_HDROP:
                has_rich = true;
                break;
            default:
                break;
        }
    }
    if (!has_image) return ClipboardDecision::NoImage;
    if (has_rich && skip_rich_content) return ClipboardDecision::SkipRichContent;
    return ClipboardDecision::Process;
}

const char* clipboard_decision_to_string(ClipboardDecision d) {
    switch (d) {
        case ClipboardDecision::NoImage: return "no-image";
        case ClipboardDecision::SkipExcluded: return "excluded-by-source";
        case ClipboardDecision::SkipRichContent: return "rich-content";
        case ClipboardDecision::Process: return "process";
    }
    return "unknown";
}

} // namespace qqss
