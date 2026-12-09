#include "config.h"
#include "gdiplus_codec.h"
#include "metadata_stripper.h"
#include "watermark_remover.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

void print_usage() {
    std::printf(
        "PureShotClean v1.1 - Screenshot Metadata & Steganographic Watermark Purifier\n"
        "Usage:\n"
        "  PureShotClean --clean <input> [output] [options]\n"
        "  PureShotClean --inspect <input>\n"
        "  PureShotClean --batch <dir> [options]\n"
        "\n"
        "Options:\n"
        "  --level=metadata|light|standard|strong   Purification intensity (default: standard)\n"
        "  --no-metadata                            Skip metadata stripping\n"
        "  --no-watermark                           Skip watermark/steganography removal\n"
        "  --no-crop                                Strictly preserve original width x height\n"
        "  --strip-color-profile                    Also remove sRGB/gAMA/ICC colour data in metadata mode\n"
        "  --recursive                              Recurse into subdirectories during --batch\n"
        "  --verify                                 Inspect output after cleaning to confirm 0 metadata\n"
        "  --config=<path>                          Load defaults from config.ini\n"
        "  --help, -h                               Show this help\n"
        "  --version, -v                            Show version\n");
}

bool read_bytes_for_inspect(const std::wstring& path, std::vector<uint8_t>& out) {
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz <= 0) {
        std::fclose(fp);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    size_t n = std::fread(out.data(), 1, static_cast<size_t>(sz), fp);
    std::fclose(fp);
    out.resize(n);
    return !out.empty();
}

int cmd_inspect(const std::wstring& path) {
    std::vector<uint8_t> bytes;
    if (!read_bytes_for_inspect(path, bytes)) {
        std::fprintf(stderr, "Error: cannot read file: %s\n", qqss::wide_to_utf8(path).c_str());
        return 2;
    }

    qqss::MetadataReport rep = qqss::inspect_image_metadata(bytes);
    qqss::ImageBuffer img;
    bool decoded = qqss::decode_image_bytes(bytes, img, nullptr);

    std::printf("File: %s\n", qqss::wide_to_utf8(path).c_str());
    std::printf("Format: %s | Size: %zu bytes\n", rep.format.c_str(), bytes.size());
    if (decoded) {
        qqss::StegoIndicators ind = qqss::analyze_stego_indicators(img);
        std::printf("Dimensions: %dx%d | HasAlpha: %s\n",
                    img.width, img.height, img.has_alpha ? "yes" : "no");
        std::printf("Alpha near-opaque (252..254) pixels: %zu (suspicious=%s)\n",
                    ind.near_opaque_alpha_pixels, ind.suspicious_alpha_stego ? "YES" : "no");
        std::printf("LSB bit-0 entropy: %.4f | Flat-region LSB flip ratio: %.4f (suspicious=%s)\n",
                    ind.lsb_bit0_entropy, ind.lsb_flat_flip_ratio, ind.suspicious_lsb ? "YES" : "no");
    }
    std::printf("Metadata items found (%zu): ", rep.stripped_items.size());
    if (rep.stripped_items.empty()) {
        std::printf("NONE\n");
    } else {
        for (size_t i = 0; i < rep.stripped_items.size(); ++i) {
            std::printf("%s%s", (i == 0 ? "" : ", "), rep.stripped_items[i].c_str());
        }
        std::printf("\n");
    }
    std::printf("Metadata bytes: %zu | Trailing EOF bytes: %zu\n",
                rep.metadata_bytes_removed, rep.trailing_bytes_removed);
    return 0;
}

bool is_supported_image_name(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = name.substr(dot);
    for (wchar_t& ch : ext) ch = static_cast<wchar_t>(towlower(ch));
    return ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" || ext == L".webp" ||
           ext == L".tif" || ext == L".tiff";
}

void collect_images_in_dir(const std::wstring& dir, bool recursive, std::vector<std::wstring>& out) {
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L".." || name == L".privacy_backup") continue;
        std::wstring full = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive) collect_images_in_dir(full, true, out);
        } else if (is_supported_image_name(name)) {
            out.push_back(full);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    qqss::GdiplusScope gdip;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) {
        print_usage();
        if (argv) LocalFree(argv);
        CoUninitialize();
        return 1;
    }

    enum class Mode { None, Clean, Inspect, Batch };
    Mode mode = Mode::None;
    std::vector<std::wstring> positional;
    qqss::PrivacyConfig cfg;
    std::wstring config_path = qqss::get_executable_dir() + L"\\config.ini";
    bool explicit_level = false;
    bool no_meta = false;
    bool no_wm = false;
    bool no_crop = false;
    bool strip_color = false;
    bool recursive = false;
    bool verify = false;
    std::string level_str = "standard";

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h") {
            print_usage();
            LocalFree(argv);
            CoUninitialize();
            return 0;
        } else if (a == L"--version" || a == L"-v") {
            std::printf("PureShotClean 1.1.0\n");
            LocalFree(argv);
            CoUninitialize();
            return 0;
        } else if (a == L"--clean") {
            mode = Mode::Clean;
        } else if (a == L"--inspect") {
            mode = Mode::Inspect;
        } else if (a == L"--batch") {
            mode = Mode::Batch;
        } else if (a.rfind(L"--level=", 0) == 0) {
            level_str = qqss::wide_to_utf8(a.substr(8));
            explicit_level = true;
        } else if (a == L"--no-metadata") {
            no_meta = true;
        } else if (a == L"--no-watermark") {
            no_wm = true;
        } else if (a == L"--no-crop") {
            no_crop = true;
        } else if (a == L"--strip-color-profile") {
            strip_color = true;
        } else if (a == L"--recursive") {
            recursive = true;
        } else if (a == L"--verify") {
            verify = true;
        } else if (a.rfind(L"--config=", 0) == 0) {
            config_path = a.substr(9);
        } else {
            positional.push_back(a);
        }
    }
    LocalFree(argv);

    qqss::load_privacy_config(config_path, cfg);
    if (explicit_level) {
        cfg.watermark_level = qqss::watermark_level_from_string(level_str);
    }
    if (no_meta) cfg.strip_metadata = false;
    if (no_wm) cfg.remove_watermark = false;
    if (no_crop) cfg.allow_micro_crop = false;
    if (strip_color) cfg.keep_color_profile = false;

    int exit_code = 0;
    if (mode == Mode::Inspect) {
        if (positional.empty()) {
            std::fprintf(stderr, "Error: --inspect requires an input path.\n");
            exit_code = 1;
        } else {
            exit_code = cmd_inspect(positional[0]);
        }
    } else if (mode == Mode::Clean) {
        if (positional.empty()) {
            std::fprintf(stderr, "Error: --clean requires an input path.\n");
            exit_code = 1;
        } else {
            std::wstring in_path = positional[0];
            std::wstring out_path = (positional.size() >= 2) ? positional[1] : in_path;
            qqss::PurifyResult res;
            if (!qqss::purify_file(in_path, out_path, cfg, res)) {
                std::fprintf(stderr, "Error: %s\n", res.error.c_str());
                exit_code = 2;
            } else {
                std::printf("Cleaned [%s] (%s -> %s): %zuB -> %zuB | stripped %zu metadata items (%zuB meta, %zuB trailing)\n",
                            qqss::watermark_level_to_string(cfg.watermark_level).c_str(),
                            res.format.c_str(), res.output_format.c_str(),
                            res.input_bytes, res.output_bytes,
                            res.metadata.stripped_items.size(),
                            res.metadata.metadata_bytes_removed,
                            res.metadata.trailing_bytes_removed);
                if (res.watermark_skipped) {
                    std::printf("Note: %s pixels cannot be re-encoded here; only metadata was removed (pixels untouched).\n",
                                res.format.c_str());
                }
                if (!res.metadata.kept_color_items.empty() && res.output_format == res.format &&
                    (!cfg.remove_watermark || cfg.watermark_level == qqss::WatermarkLevel::MetadataOnly || res.watermark_skipped)) {
                    std::printf("Kept colour-only data (KeepColorProfile=1):");
                    for (const auto& k : res.metadata.kept_color_items) std::printf(" %s", k.c_str());
                    std::printf("\n");
                }
                if (verify) {
                    std::vector<uint8_t> out_bytes;
                    if (!read_bytes_for_inspect(out_path, out_bytes)) {
                        std::fprintf(stderr, "Verify error: cannot read output\n");
                        exit_code = 3;
                    } else {
                        auto post = qqss::inspect_image_metadata(out_bytes, cfg.keep_color_profile);
                        if (post.had_metadata()) {
                            std::fprintf(stderr, "Verify FAILED: output still contains metadata!\n");
                            exit_code = 3;
                        } else {
                            std::printf("Verify PASSED: 0 metadata items, 0 trailing bytes.\n");
                        }
                    }
                }
            }
        }
    } else if (mode == Mode::Batch) {
        if (positional.empty()) {
            std::fprintf(stderr, "Error: --batch requires a directory path.\n");
            exit_code = 1;
        } else {
            std::vector<std::wstring> files;
            collect_images_in_dir(positional[0], recursive, files);
            int ok_cnt = 0, fail_cnt = 0;
            for (const auto& f : files) {
                qqss::PurifyResult res;
                if (qqss::purify_file(f, f, cfg, res)) {
                    ++ok_cnt;
                } else {
                    ++fail_cnt;
                    std::fprintf(stderr, "Failed: %s (%s)\n", qqss::wide_to_utf8(f).c_str(), res.error.c_str());
                }
            }
            std::printf("Batch complete: %d cleaned, %d failed (total %zu files).\n", ok_cnt, fail_cnt, files.size());
            if (fail_cnt > 0) exit_code = 2;
        }
    } else {
        print_usage();
        exit_code = 1;
    }

    CoUninitialize();
    return exit_code;
}
