// Minimal dependency-free unit tests for pure logic. Built by build.ps1 into build\unit_tests.exe.
#include "../src/clipboard_policy.h"
#include "../src/config.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const char* what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

using qqss::ClipboardDecision;
using qqss::ClipFormatInfo;

ClipFormatInfo cf(unsigned id) { return ClipFormatInfo{id, L""}; }
ClipFormatInfo named(const wchar_t* name) { return ClipFormatInfo{0xC100, name}; }

constexpr unsigned CF_TEXT_ = 1, CF_BITMAP_ = 2, CF_DIB_ = 8, CF_UNICODETEXT_ = 13, CF_HDROP_ = 15, CF_DIBV5_ = 17;

void test_clipboard_policy() {
    using qqss::classify_clipboard;
    // Win+Shift+S / Snipaste style: bitmap formats + PNG only
    check(classify_clipboard({cf(CF_BITMAP_), cf(CF_DIB_), cf(CF_DIBV5_), named(L"PNG")}) == ClipboardDecision::Process,
          "plain screenshot is processed");
    check(classify_clipboard({cf(CF_DIB_)}) == ClipboardDecision::Process, "bare DIB is processed");
    // Excel cell copy: text + CSV + BIFF + bitmap rendering
    check(classify_clipboard({cf(CF_UNICODETEXT_), cf(CF_TEXT_), named(L"Csv"), named(L"Biff12"), cf(CF_BITMAP_),
                              cf(CF_DIB_)}) == ClipboardDecision::SkipRichContent,
          "Excel cells are left alone");
    // Browser "copy" of a page fragment with an image
    check(classify_clipboard({named(L"HTML Format"), cf(CF_DIB_)}) == ClipboardDecision::SkipRichContent,
          "HTML + image is left alone");
    check(classify_clipboard({named(L"html format"), cf(CF_DIB_)}) == ClipboardDecision::SkipRichContent,
          "format names match case-insensitively");
    // Explorer file copy with thumbnail
    check(classify_clipboard({cf(CF_HDROP_), named(L"Shell IDList Array"), cf(CF_DIB_)}) ==
              ClipboardDecision::SkipRichContent,
          "file copies are left alone");
    // Office shapes
    check(classify_clipboard({named(L"Art::GVML ClipFormat"), named(L"PNG")}) == ClipboardDecision::SkipRichContent,
          "Office drawing objects are left alone");
    // Password managers / clipboard tools opting out
    check(classify_clipboard({cf(CF_DIB_), named(L"ExcludeClipboardContentFromMonitorProcessing")}) ==
              ClipboardDecision::SkipExcluded,
          "monitor exclusion marker is honoured");
    check(classify_clipboard({named(L"Clipboard Viewer Ignore"), cf(CF_DIB_)}) == ClipboardDecision::SkipExcluded,
          "Clipboard Viewer Ignore is honoured");
    check(classify_clipboard({named(L"ExcludeClipboardContentFromMonitorProcessing"), cf(CF_DIB_)}, false) ==
              ClipboardDecision::SkipExcluded,
          "exclusion wins even with rich-content guard disabled");
    // No image at all
    check(classify_clipboard({cf(CF_UNICODETEXT_)}) == ClipboardDecision::NoImage, "text only is ignored");
    check(classify_clipboard({}) == ClipboardDecision::NoImage, "empty clipboard is ignored");
    // Opt-out of the rich-content guard for screenshot tools that add a caption
    check(classify_clipboard({cf(CF_UNICODETEXT_), cf(CF_DIB_)}, false) == ClipboardDecision::Process,
          "ClipboardSkipRichContent=0 processes image + text");
    // Unknown private formats (e.g. a screenshot tool's own marker) do not block processing
    check(classify_clipboard({named(L"QQ_RichEdit_Format_Private"), cf(CF_DIB_)}) == ClipboardDecision::Process,
          "unknown private formats do not block");
}

void test_wildcards() {
    using qqss::match_wildcard_ci;
    check(match_wildcard_ci(L"ScreenShot_2026.png", L"screenshot*"), "case-insensitive prefix");
    check(match_wildcard_ci(L"QQ截图20261209.png", L"QQ截图*"), "CJK prefix");
    check(!match_wildcard_ci(L"photo.png", L"ScreenShot*"), "non-matching name");
    check(match_wildcard_ci(L"a.png", L"?.png"), "single char wildcard");
    auto pats = qqss::parse_pattern_list(" ScreenShot* ; QQ截图* ;;");
    check(pats.size() == 2, "pattern list trims and skips empties");
}

void test_file_name_of() {
    check(qqss::file_name_of(L"C:\\Users\\me\\Desktop\\ScreenShot.png") == L"ScreenShot.png", "file_name_of backslash");
    check(qqss::file_name_of(L"dir/a.png") == L"a.png", "file_name_of slash");
    check(qqss::file_name_of(L"plain.png") == L"plain.png", "file_name_of bare");
}

} // namespace

int main() {
    test_clipboard_policy();
    test_wildcards();
    test_file_name_of();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
