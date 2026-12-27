// The smooth upscaler (and the box filter at the end) as it was before the four-lane version in gs_texup.cpp: one
// channel at a time over the whole image. test_texup.cpp compares the two pixel for pixel.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace texup_reference {
inline float catmull(float t) {
    t = std::fabs(t);
    if (t < 1.0f)
        return 1.5f * t * t * t - 2.5f * t * t + 1.0f;
    if (t < 2.0f)
        return -0.5f * t * t * t + 2.5f * t * t - 4.0f * t + 2.0f;
    return 0.0f;
}

// Colour under alpha below kStraightRamp (of the texture's largest alpha) comes from the plain bicubic RGB, blending
// into the alpha-weighted colour as alpha rises. The game draws some textures opaque although their alpha plane is
// mostly empty (Proc Texture 621, the brown rock ground: 43 % of its texels have alpha 0); un-premultiplying turned
// their colour black. Above the ramp the colour stays alpha weighted, so cut-out edges get no fringe from the colour
// under the transparent texels.
constexpr float kStraightRamp = 6.0f / 128.0f;

inline void smoothUpscale(const uint32_t* src, uint32_t w, uint32_t h, uint32_t N, bool wrapX, bool wrapY,
                          std::vector<uint32_t>& out) {
    const uint32_t ow = w * N, oh = h * N;
    // float planes per texel: premultiplied r g b, a (0..1 of the largest alpha), straight r g b; then the per-channel
    // minimum and maximum colour of the texels with alpha in the filter footprint (only the min / max taps of a pass)
    constexpr int kP = 7, kMin = 7, kMax = 10, kAll = 13;
    uint32_t maxA = 0;
    for (size_t i = 0; i < (size_t)w * h; ++i)
        maxA = std::max(maxA, src[i] >> 24);
    const float aMax = (float)std::max(1u, maxA);
    std::vector<float> pm((size_t)w * h * kAll);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        const uint32_t c = src[i];
        // GS textures can carry useful RGB with every alpha byte zero (CT24,
        // TEXA=0, or TCC disabled): such a texture is filtered as opaque.
        const float a = maxA ? (float)(c >> 24) / aMax : 1.0f;
        for (int k = 0; k < 3; ++k) {
            const float v = (float)((c >> (8 * k)) & 255);
            pm[i * kAll + k] = v * a;
            pm[i * kAll + 4 + k] = v;
            pm[i * kAll + kMin + k] = a > 0.0f ? v : 1e9f;
            pm[i * kAll + kMax + k] = a > 0.0f ? v : -1e9f;
        }
        pm[i * kAll + 3] = a;
    }
    auto wrapIdx = [](int i, int n, bool wrap) { return wrap ? (((i % n) + n) % n) : std::clamp(i, 0, n - 1); };
    auto taps = [&](uint32_t o, uint32_t n, bool wrap, float wt[4], int idx[4]) {
        const float s = ((float)o + 0.5f) / (float)N - 0.5f;
        const int i0 = (int)std::floor(s);
        const float f = s - (float)i0;
        float ws = 0;
        for (int k = 0; k < 4; ++k) {
            wt[k] = catmull(f - (float)(k - 1));
            ws += wt[k];
        }
        for (int k = 0; k < 4; ++k) {
            wt[k] /= ws;
            idx[k] = wrapIdx(i0 + k - 1, (int)n, wrap);
        }
    };
    // horizontal pass: h rows x ow
    std::vector<float> tmp((size_t)ow * h * kAll);
    for (uint32_t ox = 0; ox < ow; ++ox) {
        float wt[4];
        int xi[4];
        taps(ox, w, wrapX, wt, xi);
        for (uint32_t y = 0; y < h; ++y) {
            float* t = &tmp[((size_t)y * ow + ox) * kAll];
            for (int c = 0; c < kP; ++c) {
                float acc = 0;
                for (int k = 0; k < 4; ++k)
                    acc += wt[k] * pm[((size_t)y * w + xi[k]) * kAll + c];
                t[c] = acc;
            }
            for (int c = 0; c < 3; ++c) {
                float lo = 1e9f, hi = -1e9f;
                for (int k = 0; k < 4; ++k) {
                    lo = std::min(lo, pm[((size_t)y * w + xi[k]) * kAll + kMin + c]);
                    hi = std::max(hi, pm[((size_t)y * w + xi[k]) * kAll + kMax + c]);
                }
                t[kMin + c] = lo;
                t[kMax + c] = hi;
            }
        }
    }
    // vertical pass + un-premultiply: alpha-weighted colour (where any alpha), plain colour, alpha and the ramp weight
    const size_t on = (size_t)ow * oh;
    std::vector<float> wcol(on * 3), scol(on * 3), al(on), cw(on);
    for (uint32_t oy = 0; oy < oh; ++oy) {
        float wt[4];
        int yi[4];
        taps(oy, h, wrapY, wt, yi);
        for (uint32_t ox = 0; ox < ow; ++ox) {
            float acc[kP] = {}, lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (int k = 0; k < 4; ++k) {
                const float* t = &tmp[((size_t)yi[k] * ow + ox) * kAll];
                for (int c = 0; c < kP; ++c)
                    acc[c] += wt[k] * t[c];
                for (int c = 0; c < 3; ++c) {
                    lo[c] = std::min(lo[c], t[kMin + c]);
                    hi[c] = std::max(hi[c], t[kMax + c]);
                }
            }
            const size_t i = (size_t)oy * ow + ox;
            al[i] = std::clamp(acc[3], 0.0f, 1.0f);
            cw[i] = std::clamp(acc[3] / kStraightRamp, 0.0f, 1.0f);
            for (int c = 0; c < 3; ++c) {
                const float plain = acc[4 + c];
                // Where the bicubic lobes leave little alpha, un-premultiplying rings far outside the colours of the
                // footprint: keep it inside their range, widened by the plain colour so an opaque texture (where both
                // agree) keeps its bicubic sharpness.
                float weighted = cw[i] > 0.0f ? acc[c] / acc[3] : plain;
                if (lo[c] <= hi[c])
                    weighted = std::clamp(weighted, std::min(lo[c], plain), std::max(hi[c], plain));
                wcol[i * 3 + c] = std::clamp(weighted, 0.0f, 255.0f);
                scol[i * 3 + c] = std::clamp(plain, 0.0f, 255.0f);
            }
        }
    }
    // Unsharp mask (3x3 binomial blur at the output resolution) on each colour, then the ramp blends them. The blur
    // of the alpha-weighted colour only takes neighbours that carry alpha, so a cut-out edge is not sharpened against
    // the colour under its transparent texels.
    const float amount = 0.45f;
    out.resize(on);
    auto cidx = [&](int x, int y) {
        x = wrapIdx(x, (int)ow, wrapX);
        y = wrapIdx(y, (int)oh, wrapY);
        return (size_t)y * ow + x;
    };
    static const float k3[3] = {0.25f, 0.5f, 0.25f};
    auto sharpen = [&](const std::vector<float>& col, int x, int y, bool alphaWeighted, float v[3]) {
        const size_t i = (size_t)y * ow + x;
        float blur[3] = {}, bw = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const size_t j = cidx(x + dx, y + dy);
                const float wgt = k3[dy + 1] * k3[dx + 1] * (alphaWeighted ? cw[j] : 1.0f);
                bw += wgt;
                for (int c = 0; c < 3; ++c)
                    blur[c] += wgt * col[j * 3 + c];
            }
        for (int c = 0; c < 3; ++c)
            v[c] = col[i * 3 + c] + (bw > 0.0f ? amount * (col[i * 3 + c] - blur[c] / bw) : 0.0f);
    };
    for (int y = 0; y < (int)oh; ++y)
        for (int x = 0; x < (int)ow; ++x) {
            const size_t i = (size_t)y * ow + x;
            const float k = cw[i];
            float vw[3] = {}, vs[3] = {};
            if (k > 0.0f)
                sharpen(wcol, x, y, true, vw);
            if (k < 1.0f)
                sharpen(scol, x, y, false, vs);
            uint32_t o = 0;
            for (int c = 0; c < 3; ++c) {
                const float v = std::clamp(vw[c] * k + vs[c] * (1.0f - k), 0.0f, 255.0f);
                o |= (uint32_t)(v + 0.5f) << (8 * c);
            }
            const uint32_t a = (uint32_t)std::clamp(al[i] * aMax + 0.5f, 0.0f, (float)maxA);
            out[i] = o | (a << 24);
        }
}

// downsample2x before its short way for texels of equal alpha
inline void downsample2x(const uint32_t* src, uint32_t w, uint32_t h, std::vector<uint32_t>& out) {
    const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
    out.resize((size_t)nw * nh);
    for (uint32_t y = 0; y < nh; ++y)
        for (uint32_t x = 0; x < nw; ++x) {
            uint32_t sa = 0, sr = 0, sg = 0, sb = 0, n = 0, wsum = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = std::min(w - 1, x * 2 + dx), sy = std::min(h - 1, y * 2 + dy);
                    const uint32_t c = src[(size_t)sy * w + sx];
                    const uint32_t a = c >> 24;
                    sa += a;
                    sr += (c & 255) * a;
                    sg += ((c >> 8) & 255) * a;
                    sb += ((c >> 16) & 255) * a;
                    wsum += a;
                    ++n;
                }
            uint32_t r, g, b;
            if (wsum) {
                r = (sr + wsum / 2) / wsum;
                g = (sg + wsum / 2) / wsum;
                b = (sb + wsum / 2) / wsum;
            } else {
                // fully transparent: plain average
                uint32_t pr = 0, pg = 0, pb = 0;
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t c = src[(size_t)std::min(h - 1, y * 2 + dy) * w + std::min(w - 1, x * 2 + dx)];
                        pr += c & 255;
                        pg += (c >> 8) & 255;
                        pb += (c >> 16) & 255;
                    }
                r = pr / 4;
                g = pg / 4;
                b = pb / 4;
            }
            out[(size_t)y * nw + x] = r | (g << 8) | (b << 16) | (((sa + n / 2) / n) << 24);
        }
}

} // namespace texup_reference
