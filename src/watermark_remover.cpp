#include "watermark_remover.h"
#include "gdiplus_codec.h"
#include "parallel.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace qqss {

namespace {

// Fast xoshiro256** PRNG seeded from Windows BCryptGenRandom
struct FastRng {
    uint64_t s[4]{};

    FastRng() {
        uint8_t seed[32]{};
        if (BCryptGenRandom(nullptr, seed, sizeof(seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            uint64_t fallback = GetTickCount64() ^ reinterpret_cast<uintptr_t>(this);
            for (int i = 0; i < 4; ++i) {
                fallback = fallback * 6364136223846793005ULL + 1442695040888963407ULL;
                s[i] = fallback | 1ULL;
            }
        } else {
            std::memcpy(s, seed, sizeof(s));
            if ((s[0] | s[1] | s[2] | s[3]) == 0) {
                s[0] = 0x9E3779B97F4A7C15ULL;
            }
        }
    }

    static inline uint64_t rotl(uint64_t x, int k) {
        return (x << k) | (x >> (64 - k));
    }

    inline uint64_t next_u64() {
        uint64_t result = rotl(s[1] * 5, 7) * 9;
        uint64_t t = s[1] << 17;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 45);
        return result;
    }

    // Uniform float in [-1.0, 1.0]
    inline float next_signed() {
        uint32_t u = static_cast<uint32_t>(next_u64() >> 40);
        return (static_cast<float>(u) / 8388607.5f) - 1.0f;
    }
};

inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return static_cast<uint8_t>(v);
}

inline uint8_t clamp_u8_f(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return static_cast<uint8_t>(v + 0.5f);
}

// Stage 1: Alpha channel sanitization
bool sanitize_alpha(ImageBuffer& img) {
    size_t n = img.pixel_count();
    bool all_near_opaque = true;
    for (size_t i = 0; i < n; ++i) {
        if (img.pixels[i * 4 + 3] < 252) {
            all_near_opaque = false;
            break;
        }
    }
    if (all_near_opaque) {
        bool changed = img.has_alpha;
        for (size_t i = 0; i < n; ++i) {
            if (img.pixels[i * 4 + 3] != 255) {
                img.pixels[i * 4 + 3] = 255;
                changed = true;
            }
        }
        img.has_alpha = false;
        return changed;
    }

    img.has_alpha = true;
    for (size_t i = 0; i < n; ++i) {
        uint8_t a = img.pixels[i * 4 + 3];
        if (a >= 252) {
            a = 255;
        } else if (a <= 3) {
            a = 0;
        } else {
            a = static_cast<uint8_t>(((static_cast<int>(a) + 2) / 4) * 4);
        }
        img.pixels[i * 4 + 3] = a;
    }
    return false;
}

// Stage 2: Structure-aware bimodal flat-panel median + tight edge-preserving bilateral filter
void remove_spatial_screen_watermark(ImageBuffer& img, WatermarkLevel level, PurifyStats* stats) {
    int radius = (level == WatermarkLevel::Light) ? 1 : 2;
    int flat_span_thresh = 6;
    float sigma_color = 4.5f;

    if (level == WatermarkLevel::Standard) {
        flat_span_thresh = 12;
        sigma_color = 7.0f;
    } else if (level == WatermarkLevel::Strong) {
        flat_span_thresh = 16;
        sigma_color = 10.0f;
    }

    // Precompute color distance LUT [0..765] for fast bilateral weighting
    std::array<float, 766> range_lut{};
    float inv_2sc2 = 1.0f / (2.0f * sigma_color * sigma_color);
    float cutoff_d = 2.5f * sigma_color;
    for (int d = 0; d < 766; ++d) {
        float avg_d = static_cast<float>(d) / 3.0f;
        range_lut[d] = (avg_d > cutoff_d) ? 0.0f : std::exp(-(avg_d * avg_d) * inv_2sc2);
    }

    // Precompute tight spatial Gaussian weights for (2*radius+1) x (2*radius+1)
    float sigma_space = (radius == 1) ? 1.0f : 1.3f;
    float inv_2ss2 = 1.0f / (2.0f * sigma_space * sigma_space);
    float spatial_w[5][5]{};
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            float d2 = static_cast<float>(dx * dx + dy * dy);
            spatial_w[dy + radius][dx + radius] = std::exp(-d2 * inv_2ss2);
        }
    }

    int w = img.width;
    int h = img.height;
    const std::vector<uint8_t>& src = img.pixels;
    std::vector<uint8_t> dst = img.pixels;

    std::atomic<size_t> flat_total{0};
    std::atomic<size_t> edge_total{0};

    parallel_bands(h, 32, [&](int row_begin, int row_end, int) {
    size_t flat_cnt = 0;
    size_t edge_cnt = 0;

    std::array<uint8_t, 25> win_r{};
    std::array<uint8_t, 25> win_g{};
    std::array<uint8_t, 25> win_b{};

    for (int y = row_begin; y < row_end; ++y) {
        int y0 = std::max(0, y - radius);
        int y1 = std::min(h - 1, y + radius);
        for (int x = 0; x < w; ++x) {
            int x0 = std::max(0, x - radius);
            int x1 = std::min(w - 1, x + radius);

            int count = 0;
            uint8_t rmin = 255, rmax = 0;
            uint8_t gmin = 255, gmax = 0;
            uint8_t bmin = 255, bmax = 0;

            for (int ny = y0; ny <= y1; ++ny) {
                const uint8_t* row = src.data() + static_cast<size_t>(ny) * static_cast<size_t>(w) * 4;
                for (int nx = x0; nx <= x1; ++nx) {
                    uint8_t r = row[nx * 4 + 0];
                    uint8_t g = row[nx * 4 + 1];
                    uint8_t b = row[nx * 4 + 2];
                    // The flat-panel median is taken over the neighbours only (centre excluded) so the
                    // replacement value never depends on the pixel's own (possibly payload-carrying) value.
                    if (ny != y || nx != x) {
                        win_r[count] = r;
                        win_g[count] = g;
                        win_b[count] = b;
                        ++count;
                    }
                    if (r < rmin) rmin = r;
                    if (r > rmax) rmax = r;
                    if (g < gmin) gmin = g;
                    if (g > gmax) gmax = g;
                    if (b < bmin) bmin = b;
                    if (b > bmax) bmax = b;
                }
            }

            int max_span = std::max({rmax - rmin, gmax - gmin, bmax - bmin});
            size_t out_idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;

            if (max_span == 0) {
                continue;
            }

            bool applied_median = false;
            if (max_span <= flat_span_thresh && count > 0) {
                int mid = count / 2;
                std::nth_element(win_r.begin(), win_r.begin() + mid, win_r.begin() + count);
                std::nth_element(win_g.begin(), win_g.begin() + mid, win_g.begin() + count);
                std::nth_element(win_b.begin(), win_b.begin() + mid, win_b.begin() + count);
                uint8_t mr = win_r[mid];
                uint8_t mg = win_g[mid];
                uint8_t mb = win_b[mid];

                // Bimodal flat-background gate: require >=45% of window pixels within +-2 of median
                int support = 0;
                for (int ny = y0; ny <= y1; ++ny) {
                    const uint8_t* row = src.data() + static_cast<size_t>(ny) * static_cast<size_t>(w) * 4;
                    for (int nx = x0; nx <= x1; ++nx) {
                        if (std::abs(static_cast<int>(row[nx * 4 + 0]) - mr) <= 2 &&
                            std::abs(static_cast<int>(row[nx * 4 + 1]) - mg) <= 2 &&
                            std::abs(static_cast<int>(row[nx * 4 + 2]) - mb) <= 2) {
                            ++support;
                        }
                    }
                }
                if (support * 20 >= count * 9) {
                    dst[out_idx + 0] = mr;
                    dst[out_idx + 1] = mg;
                    dst[out_idx + 2] = mb;
                    dst[out_idx + 3] = src[out_idx + 3];
                    ++flat_cnt;
                    applied_median = true;
                }
            }

            if (!applied_median) {
                const uint8_t cr = src[out_idx + 0];
                const uint8_t cg = src[out_idx + 1];
                const uint8_t cb = src[out_idx + 2];

                float sum_w = 0.0f;
                float sum_r = 0.0f, sum_g = 0.0f, sum_b = 0.0f;

                for (int ny = y0; ny <= y1; ++ny) {
                    const uint8_t* row = src.data() + static_cast<size_t>(ny) * static_cast<size_t>(w) * 4;
                    int sy = ny - y + radius;
                    for (int nx = x0; nx <= x1; ++nx) {
                        int sx = nx - x + radius;
                        uint8_t r = row[nx * 4 + 0];
                        uint8_t g = row[nx * 4 + 1];
                        uint8_t b = row[nx * 4 + 2];
                        int diff_sum = std::abs(static_cast<int>(r) - cr) +
                                       std::abs(static_cast<int>(g) - cg) +
                                       std::abs(static_cast<int>(b) - cb);
                        float wt = spatial_w[sy][sx] * range_lut[diff_sum];
                        if (wt > 0.0f) {
                            sum_w += wt;
                            sum_r += wt * static_cast<float>(r);
                            sum_g += wt * static_cast<float>(g);
                            sum_b += wt * static_cast<float>(b);
                        }
                    }
                }

                if (sum_w > 1e-6f) {
                    dst[out_idx + 0] = clamp_u8_f(sum_r / sum_w);
                    dst[out_idx + 1] = clamp_u8_f(sum_g / sum_w);
                    dst[out_idx + 2] = clamp_u8_f(sum_b / sum_w);
                }
                dst[out_idx + 3] = src[out_idx + 3];
                ++edge_cnt;
            }
        }
    }
    flat_total.fetch_add(flat_cnt);
    edge_total.fetch_add(edge_cnt);
    });

    img.pixels.swap(dst);
    if (stats) {
        stats->flat_pixels_median_filtered = flat_total.load();
        stats->edge_pixels_bilateral_filtered = edge_total.load();
    }
}

// 1-level 2D Haar DWT in-place helper on an aligned subgrid of (bw x bh) where bw, bh are even
void haar_dwt_2d_forward(std::vector<float>& band, int stride, int bw, int bh) {
    int hw = bw / 2;
    int hh = bh / 2;
    std::vector<float> tmp(static_cast<size_t>(bw) * static_cast<size_t>(bh));

    // Horizontal pass
    for (int y = 0; y < bh; ++y) {
        const float* row = band.data() + static_cast<size_t>(y) * stride;
        float* trow = tmp.data() + static_cast<size_t>(y) * bw;
        for (int x = 0; x < hw; ++x) {
            float a = row[x * 2];
            float b = row[x * 2 + 1];
            trow[x] = (a + b) * 0.5f;
            trow[hw + x] = (a - b) * 0.5f;
        }
    }

    // Vertical pass
    for (int y = 0; y < hh; ++y) {
        const float* r0 = tmp.data() + static_cast<size_t>(y * 2) * bw;
        const float* r1 = tmp.data() + static_cast<size_t>(y * 2 + 1) * bw;
        float* d_top = band.data() + static_cast<size_t>(y) * stride;
        float* d_bot = band.data() + static_cast<size_t>(hh + y) * stride;
        for (int x = 0; x < bw; ++x) {
            d_top[x] = (r0[x] + r1[x]) * 0.5f;
            d_bot[x] = (r0[x] - r1[x]) * 0.5f;
        }
    }
}

void haar_dwt_2d_inverse(std::vector<float>& band, int stride, int bw, int bh) {
    int hw = bw / 2;
    int hh = bh / 2;
    std::vector<float> tmp(static_cast<size_t>(bw) * static_cast<size_t>(bh));

    // Inverse vertical pass
    for (int y = 0; y < hh; ++y) {
        const float* s_top = band.data() + static_cast<size_t>(y) * stride;
        const float* s_bot = band.data() + static_cast<size_t>(hh + y) * stride;
        float* r0 = tmp.data() + static_cast<size_t>(y * 2) * bw;
        float* r1 = tmp.data() + static_cast<size_t>(y * 2 + 1) * bw;
        for (int x = 0; x < bw; ++x) {
            r0[x] = s_top[x] + s_bot[x];
            r1[x] = s_top[x] - s_bot[x];
        }
    }

    // Inverse horizontal pass
    for (int y = 0; y < bh; ++y) {
        const float* trow = tmp.data() + static_cast<size_t>(y) * bw;
        float* row = band.data() + static_cast<size_t>(y) * stride;
        for (int x = 0; x < hw; ++x) {
            float l = trow[x];
            float h = trow[hw + x];
            row[x * 2] = l + h;
            row[x * 2 + 1] = l - h;
        }
    }
}

struct Dct8x8 {
    float c[8][8]{};
    Dct8x8() {
        constexpr double pi = 3.14159265358979323846;
        for (int k = 0; k < 8; ++k) {
            double alpha = (k == 0) ? std::sqrt(1.0 / 8.0) : std::sqrt(2.0 / 8.0);
            for (int n = 0; n < 8; ++n) {
                c[k][n] = static_cast<float>(alpha * std::cos(((2.0 * n + 1.0) * k * pi) / 16.0));
            }
        }
    }

    void forward(const float in[8][8], float out[8][8]) const {
        float tmp[8][8]{};
        for (int i = 0; i < 8; ++i) {
            for (int k = 0; k < 8; ++k) {
                float s = 0.0f;
                for (int n = 0; n < 8; ++n) s += in[i][n] * c[k][n];
                tmp[i][k] = s;
            }
        }
        for (int k = 0; k < 8; ++k) {
            for (int j = 0; j < 8; ++j) {
                float s = 0.0f;
                for (int n = 0; n < 8; ++n) s += c[k][n] * tmp[n][j];
                out[k][j] = s;
            }
        }
    }

    void inverse(const float in[8][8], float out[8][8]) const {
        float tmp[8][8]{};
        for (int i = 0; i < 8; ++i) {
            for (int n = 0; n < 8; ++n) {
                float s = 0.0f;
                for (int k = 0; k < 8; ++k) s += in[i][k] * c[k][n];
                tmp[i][n] = s;
            }
        }
        for (int n = 0; n < 8; ++n) {
            for (int j = 0; j < 8; ++j) {
                float s = 0.0f;
                for (int k = 0; k < 8; ++k) s += c[k][n] * tmp[k][j];
                out[n][j] = s;
            }
        }
    }
};

// Stage 3: Edge-protected 4:4:4 frequency-domain scrubbing (bilateral chroma + edge-protected Haar DWT + LL1 pair scrub + shifted 8x8 DCT)
// All per-pixel / per-block loops run in parallel bands; every band owns an independent CSPRNG-seeded generator.
void scrub_frequency_domain(ImageBuffer& img, WatermarkLevel level) {
    int w = img.width;
    int h = img.height;
    size_t n = img.pixel_count();

    std::vector<float> Y(n), Cb(n), Cr(n);
    parallel_bands(h, 64, [&](int y0, int y1, int) {
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) {
            float r = static_cast<float>(img.pixels[i * 4 + 0]);
            float g = static_cast<float>(img.pixels[i * 4 + 1]);
            float b = static_cast<float>(img.pixels[i * 4 + 2]);
            Y[i] = 0.299f * r + 0.587f * g + 0.114f * b;
            Cb[i] = 128.0f - 0.168736f * r - 0.331264f * g + 0.5f * b;
            Cr[i] = 128.0f + 0.5f * r - 0.418688f * g - 0.081312f * b;
        }
    });

    // 3a. Edge-gated bilateral chroma smoothing (preserves crisp 4:4:4 colored UI text & icons)
    {
        std::vector<float> cb2(n), cr2(n);
        parallel_bands(h, 32, [&](int row_begin, int row_end, int) {
            for (int y = row_begin; y < row_end; ++y) {
                int ym = std::max(0, y - 1);
                int yp = std::min(h - 1, y + 1);
                for (int x = 0; x < w; ++x) {
                    int xm = std::max(0, x - 1);
                    int xp = std::min(w - 1, x + 1);
                    size_t cidx = static_cast<size_t>(y) * w + x;
                    float cy = Y[cidx];
                    float ccb = Cb[cidx];
                    float ccr = Cr[cidx];
                    float sb = 0.0f, sr = 0.0f, sw = 0.0f;
                    for (int ny : {ym, y, yp}) {
                        for (int nx : {xm, x, xp}) {
                            size_t idx = static_cast<size_t>(ny) * w + nx;
                            if (std::abs(Y[idx] - cy) <= 12.0f &&
                                (std::abs(Cb[idx] - ccb) + std::abs(Cr[idx] - ccr)) <= 18.0f) {
                                sb += Cb[idx];
                                sr += Cr[idx];
                                sw += 1.0f;
                            }
                        }
                    }
                    cb2[cidx] = (sw > 0.0f) ? (sb / sw) : ccb;
                    cr2[cidx] = (sw > 0.0f) ? (sr / sw) : ccr;
                }
            }
        });
        Cb.swap(cb2);
        Cr.swap(cr2);
    }

    static const Dct8x8 dct;
    bool is_strong = (level == WatermarkLevel::Strong);

    // 3b. Edge-protected Haar DWT + surgical LL1 mid-frequency symmetric-pair scrubbing
    int bw = (w / 4) * 4;
    int bh = (h / 4) * 4;
    if (bw >= 8 && bh >= 8) {
        haar_dwt_2d_forward(Y, w, bw, bh);

        int hw = bw / 2;
        int hh = bh / 2;

        // Surgical LL1 8x8 DCT mid-frequency symmetric-pair scrub (targets DWT-DCT/SVD blind watermarks without blurring edges)
        if (hw >= 8 && hh >= 8) {
            float pair_thresh = is_strong ? 36.0f : 28.0f;
            float pair_blend = is_strong ? 0.15f : 0.35f;
            float pair_jitter = is_strong ? 3.0f : 1.8f;

            auto scrub_ll1_blocks = [&](int ox, int oy) {
                int block_rows = (hh - oy) / 8;
                parallel_bands(block_rows, 4, [&](int r0, int r1, int) {
                    FastRng rng;
                    float blk[8][8]{};
                    float coeff[8][8]{};
                    float rec[8][8]{};
                    for (int br = r0; br < r1; ++br) {
                        int by = oy + br * 8;
                        for (int bx = ox; bx + 8 <= hw; bx += 8) {
                            for (int i = 0; i < 8; ++i) {
                                for (int j = 0; j < 8; ++j) {
                                    blk[i][j] = Y[static_cast<size_t>(by + i) * w + (bx + j)] - 128.0f;
                                }
                            }
                            dct.forward(blk, coeff);

                            float max_ac = 0.0f;
                            for (int u = 0; u < 8; ++u) {
                                for (int v = 0; v < 8; ++v) {
                                    if (u == 0 && v == 0) continue;
                                    max_ac = std::max(max_ac, std::abs(coeff[u][v]));
                                }
                            }
                            if (max_ac < 1.2f) continue;

                            for (int u = 1; u < 8; ++u) {
                                for (int v = u + 1; v < 8; ++v) {
                                    int freq = u + v;
                                    if (freq >= 3 && freq <= 9) {
                                        float c1 = coeff[u][v];
                                        float c2 = coeff[v][u];
                                        float diff = c1 - c2;
                                        if (std::abs(diff) <= pair_thresh) {
                                            float avg = 0.5f * (c1 + c2);
                                            float new_half = 0.5f * diff * pair_blend + rng.next_signed() * pair_jitter;
                                            coeff[u][v] = avg + new_half;
                                            coeff[v][u] = avg - new_half;
                                        }
                                    }
                                }
                            }

                            dct.inverse(coeff, rec);
                            for (int i = 0; i < 8; ++i) {
                                for (int j = 0; j < 8; ++j) {
                                    Y[static_cast<size_t>(by + i) * w + (bx + j)] = rec[i][j] + 128.0f;
                                }
                            }
                        }
                    }
                });
            };

            scrub_ll1_blocks(0, 0);
            if (is_strong && hw >= 12 && hh >= 12) {
                scrub_ll1_blocks(4, 4);
            }
        }

        // Level-2 Haar on LL1 in Strong mode: only perturb low-amplitude detail coefficients, protect sharp edges
        if (is_strong && hw >= 4 && hh >= 4) {
            haar_dwt_2d_forward(Y, w, hw, hh);
            int qw = hw / 2;
            int qh = hh / 2;
            parallel_bands(hh, 64, [&](int y0, int y1, int) {
                FastRng rng;
                for (int y = y0; y < y1; ++y) {
                    for (int x = 0; x < hw; ++x) {
                        if (y >= qh || x >= qw) {
                            size_t idx = static_cast<size_t>(y) * w + x;
                            float ad = std::abs(Y[idx]);
                            if (ad >= 1.0f && ad <= 16.0f) {
                                Y[idx] = Y[idx] * 0.82f + rng.next_signed() * 1.3f;
                            }
                        }
                    }
                }
            });
            haar_dwt_2d_inverse(Y, w, hw, hh);
        }

        // Level-1 detail subbands (LH1, HL1, HH1): never attenuate sharp edges (|d| > detail_thresh)
        float detail_thresh = is_strong ? 18.0f : 12.0f;
        float dwt_atten = is_strong ? 0.80f : 0.88f;
        float dwt_jitter = is_strong ? 1.3f : 0.8f;

        parallel_bands(bh, 64, [&](int y0, int y1, int) {
            FastRng rng;
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < bw; ++x) {
                    if (y >= hh || x >= hw) {
                        size_t idx = static_cast<size_t>(y) * w + x;
                        float ad = std::abs(Y[idx]);
                        if (ad >= 1.0f && ad <= detail_thresh) {
                            Y[idx] = Y[idx] * dwt_atten + rng.next_signed() * dwt_jitter;
                        }
                    }
                }
            }
        });
        haar_dwt_2d_inverse(Y, w, bw, bh);
    }

    // 3c. Edge- & flat-protected shifted 8x8 Block DCT mid-frequency perturbation (zero high-freq Gibbs ringing)
    if (w >= 16 && h >= 16) {
        int ox = is_strong ? 5 : 3;
        int oy = 3;
        float q_step = is_strong ? 4.5f : 2.5f;
        float dct_jitter = is_strong ? 1.4f : 0.8f;
        float max_delta = is_strong ? 4.0f : 2.2f;

        int block_rows = (h - oy) / 8;
        parallel_bands(block_rows, 4, [&](int r0, int r1, int) {
            FastRng rng;
            float blk[8][8]{};
            float coeff[8][8]{};
            float rec[8][8]{};
            for (int br = r0; br < r1; ++br) {
                int by = oy + br * 8;
                for (int bx = ox; bx + 8 <= w; bx += 8) {
                    for (int i = 0; i < 8; ++i) {
                        for (int j = 0; j < 8; ++j) {
                            blk[i][j] = Y[static_cast<size_t>(by + i) * w + (bx + j)] - 128.0f;
                        }
                    }
                    dct.forward(blk, coeff);

                    float max_ac = 0.0f;
                    for (int u = 0; u < 8; ++u) {
                        for (int v = 0; v < 8; ++v) {
                            if (u == 0 && v == 0) continue;
                            max_ac = std::max(max_ac, std::abs(coeff[u][v]));
                        }
                    }
                    if (max_ac < 1.5f) continue;

                    for (int u = 0; u < 8; ++u) {
                        for (int v = 0; v < 8; ++v) {
                            int freq = u + v;
                            if (freq >= 3 && freq <= 8) {
                                float val = coeff[u][v];
                                float qv = std::round(val / q_step) * q_step + rng.next_signed() * dct_jitter;
                                float delta = std::max(-max_delta, std::min(max_delta, qv - val));
                                coeff[u][v] = val + delta;
                            }
                        }
                    }
                    dct.inverse(coeff, rec);
                    for (int i = 0; i < 8; ++i) {
                        for (int j = 0; j < 8; ++j) {
                            Y[static_cast<size_t>(by + i) * w + (bx + j)] = rec[i][j] + 128.0f;
                        }
                    }
                }
            }
        });
    }

    // Convert YCbCr -> RGB
    parallel_bands(h, 64, [&](int y0, int y1, int) {
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) {
            float yv = Y[i];
            float cb = Cb[i] - 128.0f;
            float cr = Cr[i] - 128.0f;
            float r = yv + 1.402f * cr;
            float g = yv - 0.344136f * cb - 0.714136f * cr;
            float b = yv + 1.772f * cb;
            img.pixels[i * 4 + 0] = clamp_u8_f(r);
            img.pixels[i * 4 + 1] = clamp_u8_f(g);
            img.pixels[i * 4 + 2] = clamp_u8_f(b);
        }
    });
}

void crop_top_left(ImageBuffer& img, int crop_x, int crop_y) {
    if (crop_x <= 0 && crop_y <= 0) return;
    if (crop_x >= img.width || crop_y >= img.height) return;
    int nw = img.width - crop_x;
    int nh = img.height - crop_y;
    std::vector<uint8_t> out(static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4);
    for (int y = 0; y < nh; ++y) {
        const uint8_t* src_row = img.pixels.data() +
            (static_cast<size_t>(y + crop_y) * static_cast<size_t>(img.width) + static_cast<size_t>(crop_x)) * 4;
        uint8_t* dst_row = out.data() + static_cast<size_t>(y) * static_cast<size_t>(nw) * 4;
        std::memcpy(dst_row, src_row, static_cast<size_t>(nw) * 4);
    }
    img.width = nw;
    img.height = nh;
    img.pixels.swap(out);
}

// Stage 4: Blur-free geometric grid desynchronization (zero resampling blur)
bool desync_geometry(ImageBuffer& img, WatermarkLevel level, bool allow_micro_crop) {
    if (level == WatermarkLevel::Light || img.width < 64 || img.height < 64) {
        return false;
    }
    if (level == WatermarkLevel::Standard) {
        if (allow_micro_crop) {
            crop_top_left(img, 1, 1);
            return true;
        }
        return false;
    }

    // Strong: asymmetric prime (3, 2) micro-crop breaks 1-level/2-level DWT & 4x4/8x8 DCT grids with ZERO blur
    bool changed = false;
    if (allow_micro_crop) {
        crop_top_left(img, 3, 2);
        changed = true;
    }

    // Imperceptible gamma micro-shift (1.006, max delta ~0.4/255, preserves 0 and 255 exact)
    std::array<uint8_t, 256> gamma_lut{};
    gamma_lut[0] = 0;
    gamma_lut[255] = 255;
    for (int i = 1; i < 255; ++i) {
        double norm = static_cast<double>(i) / 255.0;
        gamma_lut[i] = clamp_u8_f(static_cast<float>(std::pow(norm, 1.006) * 255.0));
    }
    size_t n = img.pixel_count();
    for (size_t i = 0; i < n; ++i) {
        img.pixels[i * 4 + 0] = gamma_lut[img.pixels[i * 4 + 0]];
        img.pixels[i * 4 + 1] = gamma_lut[img.pixels[i * 4 + 1]];
        img.pixels[i * 4 + 2] = gamma_lut[img.pixels[i * 4 + 2]];
    }
    return changed;
}

// Stage 6: Lattice-free LSB randomization
// - Channels that are perfectly constant over their 4-neighbourhood (flat UI panels) are left untouched:
//   they carry no per-pixel payload and stay noise-free. Stage 2 computes its flat-panel median WITHOUT the
//   centre pixel, so a patch flattened by the median carries no trace of each pixel's own LSB payload.
// - Every other channel value receives zero-mean CSPRNG noise drawn from {-2,-1,0,1,2} with weights
//   {1,2,2,2,1}/8. That distribution is exactly uniform modulo 4, so the two least significant bits of the
//   output are statistically independent of the input (1-bit and 2-bit LSB payloads are destroyed) while
//   the mean error stays 0 and no fixed quantization lattice (e.g. "all values are multiples of 4") is left
//   behind as a tool fingerprint.
// - Values within 1 of the range limits get their two low bits redrawn uniformly inside the aligned
//   [0..3] / [252..255] bucket instead, so clipping cannot bias them; large black/white areas are flat
//   and therefore stay exact.
void scrub_lsb(ImageBuffer& img) {
    int w = img.width;
    int h = img.height;
    std::vector<uint8_t> src = img.pixels;

    parallel_bands(h, 64, [&](int row_begin, int row_end, int) {
        FastRng rng;
        uint64_t bits = 0;
        int bits_left = 0;
        auto next_noise = [&]() -> int {
            if (bits_left < 4) {
                bits = rng.next_u64();
                bits_left = 64;
            }
            int sel = static_cast<int>(bits & 7ULL);
            bool negate_two = ((bits >> 3) & 1ULL) != 0;
            bits >>= 4;
            bits_left -= 4;
            // P(-1)=P(0)=P(+1)=2/8, P(+2)=P(-2)=1/8  ->  uniform modulo 4, zero mean
            static constexpr int table[8] = {-1, -1, 0, 0, 1, 1, 2, 2};
            int v = table[sel];
            if (v == 2 && negate_two) v = -2;
            return v;
        };

        for (int y = row_begin; y < row_end; ++y) {
            int ym = std::max(0, y - 1);
            int yp = std::min(h - 1, y + 1);
            const uint8_t* row_s = src.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
            const uint8_t* row_u = src.data() + static_cast<size_t>(ym) * static_cast<size_t>(w) * 4;
            const uint8_t* row_d = src.data() + static_cast<size_t>(yp) * static_cast<size_t>(w) * 4;
            uint8_t* row_o = img.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;

            for (int x = 0; x < w; ++x) {
                int xm = std::max(0, x - 1);
                int xp = std::min(w - 1, x + 1);
                for (int c = 0; c < 3; ++c) {
                    int v = row_s[x * 4 + c];
                    if (row_s[xm * 4 + c] == v && row_s[xp * 4 + c] == v &&
                        row_u[x * 4 + c] == v && row_d[x * 4 + c] == v) {
                        continue;
                    }
                    if (v <= 1 || v >= 254) {
                        // Near the range limits additive noise would clip and bias the LSBs:
                        // redraw the two low bits uniformly inside the aligned [0..3] / [252..255] bucket.
                        row_o[x * 4 + c] = static_cast<uint8_t>((v & ~3) | (next_noise() & 3));
                    } else {
                        row_o[x * 4 + c] = clamp_u8(v + next_noise());
                    }
                }
            }
        }
    });
}

bool read_file_bytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (1LL << 31);
    if (ok) {
        out.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

bool write_all_flushed(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = data.empty() ||
              (WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size());
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

// Copies the Mark-of-the-Web stream so a cleaned copy of a downloaded file is still treated as untrusted.
void copy_zone_identifier(const std::wstring& from, const std::wstring& to) {
    std::vector<uint8_t> zone;
    if (read_file_bytes(from + L":Zone.Identifier", zone) && !zone.empty()) {
        write_all_flushed(to + L":Zone.Identifier", zone);
    }
}

// Writes via a temp file. Existing targets are swapped in with ReplaceFileW, which keeps the original file's
// identity: creation time, ACLs, attributes and alternate data streams such as Zone.Identifier (MOTW).
bool write_file_bytes_atomic(const std::wstring& path, const std::vector<uint8_t>& data) {
    std::wstring tmp = path + L".privacy_tmp";
    if (!write_all_flushed(tmp, data)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (ReplaceFileW(path.c_str(), tmp.c_str(), nullptr,
                         REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr)) {
            return true;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// Container implied by the file name; empty when the extension is unknown.
std::string format_from_extension(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return "";
    std::wstring ext = path.substr(dot + 1);
    for (wchar_t& ch : ext) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    if (ext == L"jpg" || ext == L"jpeg" || ext == L"jfif") return "JPEG";
    if (ext == L"bmp" || ext == L"dib") return "BMP";
    if (ext == L"webp") return "WEBP";
    if (ext == L"png") return "PNG";
    if (ext == L"tif" || ext == L"tiff") return "TIFF";
    if (ext == L"gif") return "GIF";
    return "";
}

bool is_encodable(const std::string& fmt) {
    return fmt == "PNG" || fmt == "JPEG" || fmt == "BMP" || fmt == "TIFF";
}

// The written container always matches the output file name, so a ".png" never silently contains JPEG data.
// Unknown extensions keep the input's container (or PNG when that cannot be re-encoded).
std::string choose_output_format(const std::wstring& output_path, const std::string& input_fmt) {
    std::string by_ext = format_from_extension(output_path);
    if (!by_ext.empty()) return by_ext;
    return is_encodable(input_fmt) ? input_fmt : "PNG";
}

bool encode_as(const ImageBuffer& img, const std::string& fmt, bool strip_meta, std::vector<uint8_t>& out) {
    if (fmt == "JPEG") return encode_jpeg_bytes(img, 98, out, strip_meta);
    if (fmt == "BMP") return encode_bmp_bytes(img, out);
    if (fmt == "TIFF") return encode_tiff_bytes(img, out);
    if (fmt == "PNG") return encode_png_bytes(img, out, strip_meta);
    return false;
}

} // namespace

bool purify_image(ImageBuffer& img, const PurifyOptions& opts, PurifyStats* stats) {
    if (img.empty()) return false;
    PurifyStats st;
    st.orig_width = img.width;
    st.orig_height = img.height;

    if (!opts.remove_watermark || opts.level == WatermarkLevel::MetadataOnly) {
        st.final_width = img.width;
        st.final_height = img.height;
        if (stats) *stats = st;
        return true;
    }

    // Stage 1: Alpha Sanitization
    st.alpha_flattened = sanitize_alpha(img);

    // Stage 2: Range-Gated Selective Median + Edge-Preserving Bilateral Filter
    remove_spatial_screen_watermark(img, opts.level, &st);

    // Stage 3: Frequency-Domain Scrubbing (Standard & Strong)
    if (opts.level == WatermarkLevel::Standard || opts.level == WatermarkLevel::Strong) {
        scrub_frequency_domain(img, opts.level);
        st.frequency_scrubbed = true;
    }

    // Stage 4: Geometric Grid Desynchronization
    st.geometry_desynced = desync_geometry(img, opts.level, opts.allow_micro_crop);

    // Stage 5: 4:4:4 DCT quantization is now handled natively in Stage 3 without 4:2:0 JPEG chroma bleed
    st.jpeg_requantized = false;

    // Stage 6: Lattice-free CSPRNG LSB randomization (uniform mod 4, zero-mean)
    scrub_lsb(img);
    st.lsb_scrubbed = true;

    st.final_width = img.width;
    st.final_height = img.height;
    if (stats) *stats = st;
    return true;
}

bool purify_file(const std::wstring& input_path,
                 const std::wstring& output_path,
                 const PrivacyConfig& cfg,
                 PurifyResult& result) {
    result = PurifyResult{};

    std::vector<uint8_t> in_bytes;
    if (!read_file_bytes(input_path, in_bytes)) {
        result.error = "Failed to read input file";
        return false;
    }
    result.input_bytes = in_bytes.size();

    std::string fmt = detect_image_format(in_bytes);
    if (fmt == "UNKNOWN") {
        std::string by_ext = format_from_extension(input_path);
        fmt = by_ext.empty() ? "UNKNOWN" : by_ext;
    }
    result.format = fmt;
    result.metadata = inspect_image_metadata(in_bytes, cfg.keep_color_profile);

    bool same_path = (_wcsicmp(input_path.c_str(), output_path.c_str()) == 0);
    std::string out_fmt = choose_output_format(output_path, fmt);
    bool keep_color = cfg.keep_color_profile;

    auto finish = [&](const std::vector<uint8_t>& bytes, const std::string& written_fmt) -> bool {
        if (!write_file_bytes_atomic(output_path, bytes)) {
            result.error = "Failed to write output file";
            return false;
        }
        if (!same_path) copy_zone_identifier(input_path, output_path);
        result.output_bytes = bytes.size();
        result.output_hash = fnv1a64(bytes.data(), bytes.size());
        result.output_format = written_fmt;
        result.success = true;
        return true;
    };

    bool do_watermark = cfg.remove_watermark && (cfg.watermark_level != WatermarkLevel::MetadataOnly);
    bool do_metadata = cfg.strip_metadata;

    // WebP / GIF cannot be re-encoded without extra codecs: only the lossless container cleanup applies, and
    // only when the output keeps the same container (never write foreign bytes behind a misleading extension).
    bool pixel_reencode_possible = is_encodable(fmt) || fmt == "UNKNOWN";
    if (do_watermark && !pixel_reencode_possible) {
        result.watermark_skipped = true;
        do_watermark = false;
    }

    if (!do_watermark && !do_metadata) {
        return finish(in_bytes, fmt);
    }

    // Lossless metadata-only path (pixels untouched)
    if (!do_watermark) {
        std::vector<uint8_t> stripped;
        if (out_fmt == fmt && strip_metadata_auto(in_bytes, stripped, &result.metadata, keep_color)) {
            return finish(stripped, fmt);
        }
        if (!is_encodable(out_fmt) || (!is_encodable(fmt) && fmt != "UNKNOWN")) {
            result.error = "Format " + fmt + " -> " + out_fmt + " is not supported (use a .png output path)";
            return false;
        }
        // Container change requested (e.g. TIFF input, or .jpg -> .png): decode and re-encode cleanly.
        ImageBuffer img;
        if (!decode_image_bytes(in_bytes, img, nullptr)) {
            result.error = "Unsupported or corrupted image format";
            return false;
        }
        std::vector<uint8_t> out_bytes;
        if (!encode_as(img, out_fmt, true, out_bytes)) {
            result.error = "Failed to encode cleaned file";
            return false;
        }
        return finish(out_bytes, out_fmt);
    }

    if (!is_encodable(out_fmt)) {
        result.error = "Cannot write " + out_fmt + " output; choose a .png/.jpg/.bmp/.tif output path";
        return false;
    }

    ImageBuffer img;
    if (!decode_image_bytes(in_bytes, img, nullptr)) {
        result.error = "Failed to decode image pixels";
        return false;
    }

    PurifyOptions opts;
    opts.strip_metadata = cfg.strip_metadata;
    opts.remove_watermark = cfg.remove_watermark;
    opts.level = cfg.watermark_level;
    opts.allow_micro_crop = cfg.allow_micro_crop;

    if (!purify_image(img, opts, &result.stats)) {
        result.error = "Failed during image purification";
        return false;
    }

    std::vector<uint8_t> out_bytes;
    if (!encode_as(img, out_fmt, cfg.strip_metadata, out_bytes)) {
        result.error = "Failed to encode output file";
        return false;
    }
    return finish(out_bytes, out_fmt);
}

StegoIndicators analyze_stego_indicators(const ImageBuffer& img) {
    StegoIndicators ind;
    if (img.empty()) return ind;

    size_t n = img.pixel_count();
    size_t bit0_ones = 0;
    size_t flat_pairs = 0;
    size_t flat_bit0_diff = 0;

    for (size_t i = 0; i < n; ++i) {
        uint8_t r = img.pixels[i * 4 + 0];
        uint8_t g = img.pixels[i * 4 + 1];
        uint8_t b = img.pixels[i * 4 + 2];
        uint8_t a = img.pixels[i * 4 + 3];
        if (a >= 252 && a <= 254) {
            ++ind.near_opaque_alpha_pixels;
        }
        bit0_ones += (r & 1U) + (g & 1U) + (b & 1U);
    }

    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x + 1 < img.width; ++x) {
            size_t i0 = (static_cast<size_t>(y) * img.width + x) * 4;
            size_t i1 = i0 + 4;
            for (int c = 0; c < 3; ++c) {
                int v0 = img.pixels[i0 + c];
                int v1 = img.pixels[i1 + c];
                // Adjacent pixels in smooth/flat areas having diff == 1 (classic LSB embedding signature)
                if (std::abs(v0 - v1) <= 1 && v0 != 0 && v0 != 255) {
                    ++flat_pairs;
                    if ((v0 & 1) != (v1 & 1)) {
                        ++flat_bit0_diff;
                    }
                }
            }
        }
    }

    double total_bits = static_cast<double>(n) * 3.0;
    double p1 = static_cast<double>(bit0_ones) / total_bits;
    double p0 = 1.0 - p1;
    double H = 0.0;
    if (p1 > 1e-9 && p1 < 1.0 - 1e-9) {
        H = -(p1 * std::log2(p1) + p0 * std::log2(p0));
    }
    ind.lsb_bit0_entropy = H;
    ind.lsb_flat_flip_ratio = (flat_pairs > 0) ? (static_cast<double>(flat_bit0_diff) / static_cast<double>(flat_pairs)) : 0.0;
    ind.suspicious_alpha_stego = (ind.near_opaque_alpha_pixels > 16);
    ind.suspicious_lsb = (ind.lsb_bit0_entropy > 0.96 && ind.lsb_flat_flip_ratio > 0.35);
    return ind;
}

} // namespace qqss
