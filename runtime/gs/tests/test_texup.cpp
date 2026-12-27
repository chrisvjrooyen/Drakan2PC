// Unit tests + CLI for the texture upscaler core (gs_texup.h; no GPU needed).
//   gsr_test_texup                              run the self tests
//   gsr_test_texup --file in.png --factor 4 --algo xbrz|smooth|auto --out out.png [--wrap]   upscale one image (timing
//   printed)
#include "gs_texup.h"
#include "texup_reference.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace gsr::texup;

static int g_fail = 0, g_n = 0;
#define CHECK(c, msg)                                                                                                  \
    do {                                                                                                               \
        ++g_n;                                                                                                         \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("  [FAIL] %s\n", msg);                                                                         \
        } else                                                                                                         \
            std::printf("  [ok] %s\n", msg);                                                                           \
    } while (0)

static uint32_t px(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 0x80) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

int main(int argc, char** argv) {
    // Replacement packs depend on stable hashes, including odd pixel counts.
    bool rgbHashesMatch = true;
    uint32_t random = 0x17391u;
    for (uint32_t w : {0u, 1u, 3u, 16u, 127u})
        for (uint32_t h : {0u, 1u, 3u, 32u}) {
            std::vector<uint32_t> rgba((size_t)w * h), rgb(rgba.size());
            for (size_t i = 0; i < rgba.size(); ++i) {
                random = random * 1664525u + 1013904223u;
                rgba[i] = random;
                rgb[i] = random & 0x00FFFFFFu;
            }
            rgbHashesMatch &= hashContentRgb(rgba.data(), w, h) == hashContent(rgb.data(), w, h);
        }
    CHECK(rgbHashesMatch, "RGB hash matches legacy masked-image lookup, including empty and odd dimensions");
    CHECK(contentPolicy(false, false).automaticScale && contentPolicy(false, false).externalFiles,
          "ordinary textures allow scaling and external packs");
    CHECK(contentPolicy(true, false).automaticScale && !contentPolicy(true, false).externalFiles,
          "generated font keeps automatic scaling without dump or external replacement");
    CHECK(!contentPolicy(false, true).automaticScale && !contentPolicy(false, true).externalFiles,
          "explicit user exclusion still disables texture changes");
    CHECK(!contentPolicy(true, true).automaticScale && !contentPolicy(true, true).externalFiles,
          "user exclusion also wins for generated content");
    {
        // The intro sky ramp: a 64x64 CT24 texture with two written bands in random memory.
        std::vector<uint32_t> ramp(64 * 64);
        uint32_t random = 12345;
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                random = random * 1664525u + 1013904223u;
                const bool written = y <= 8 || (y >= 33 && y <= 38);
                ramp[y * 64 + x] = written ? 0x004a6274u + y : (random >> 8) & 0x00FFFFFFu;
            }
        CHECK(looksUninitialized(ramp.data(), 64, 64), "random rows around a sampled band are left native");
        std::vector<uint32_t> art(64 * 64);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                random = random * 1664525u + 1013904223u;
                const uint32_t v = 96 + ((x / 4 + y / 4) % 2) * 40 + ((random >> 24) & 31);
                art[y * 64 + x] = 0x80000000u | v | (v << 8) | ((v / 2) << 16);
            }
        CHECK(!looksUninitialized(art.data(), 64, 64), "checkered grainy art still upscales");
        // The Ruined Village night sky ramp: the same bands in sparse random memory (most words zero), whose rows
        // average under 60 levels between neighbours.
        std::vector<uint32_t> sparse(64 * 64);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                random = random * 1664525u + 1013904223u;
                const bool written = y <= 6 || (y >= 32 && y <= 38);
                const uint32_t noise = (random >> 29) < 2 ? (random >> 4) & 0x007F7F7Fu : 0u;
                sparse[y * 64 + x] = written ? 0x00705452u : noise;
            }
        CHECK(looksUninitialized(sparse.data(), 64, 64, true),
              "sparse random rows around a sampled band are left native");
        CHECK(!looksUninitialized(sparse.data(), 64, 64, false),
              "the sparse test is only for raw 24-bit colour (palette and 32-bit art can look like it)");
        // Art with sharp detail in fewer than half of its rows (an icon atlas: edges of 70 levels every two texels in
        // 40 % of the rows, flat colour elsewhere) still upscales.
        std::vector<uint32_t> atlas(64 * 64);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                const bool detailed = (y % 5) < 2;
                const uint32_t v = detailed && (x / 2) % 2 ? 170u : 100u;
                atlas[y * 64 + x] = 0x80000000u | v | (v << 8) | (v << 16);
            }
        CHECK(!looksUninitialized(atlas.data(), 64, 64, true), "an atlas with sharp edges in some rows still upscales");
    }
    {
        // The GUI page's jobs (urgent lane) start before queued background upscales; each lane keeps its order.
        std::vector<int> order;
        std::mutex orderMu;
        std::atomic<bool> release{false}, started{false};
        {
            Pool pool(1);
            pool.submit([&] {
                started = true;
                while (!release)
                    std::this_thread::yield();
            });
            while (!started)
                std::this_thread::yield();
            auto record = [&](int id) {
                return [&order, &orderMu, id] {
                    std::lock_guard<std::mutex> lk(orderMu);
                    order.push_back(id);
                };
            };
            pool.submit(record(1));
            pool.submit(record(2));
            pool.submit(record(10), true);
            pool.submit(record(11), true);
            release = true;
        } // joins after draining both lanes
        CHECK((order == std::vector<int>{10, 11, 1, 2}), "urgent pool jobs run before queued background jobs");
    }
    // The four-lane smooth upscaler gives the pixels of the plain one, and work shared out over threads gives the
    // pixels of one thread, also while every worker is busy.
    {
        Pool pool(3);
        const RowSharer share = [&](uint32_t n, const std::function<void(uint32_t, uint32_t)>& rows) {
            pool.shareRows(n, rows);
        };
        uint32_t seed = 12345;
        const auto random = [&] { return (seed = seed * 1664525u + 1013904223u) >> 8; };
        int smoothDiffer = 0, sharedDiffer = 0, mipDiffer = 0, images = 0;
        const uint32_t sizes[][2] = {{1, 1}, {2, 5}, {8, 8}, {16, 4}, {33, 17}, {64, 64}, {128, 32}};
        for (const auto& size : sizes)
            for (int kind = 0; kind < 5; ++kind)
                for (int wrap = 0; wrap < 4; ++wrap)
                    for (uint32_t factor : {2u, 4u, 8u}) {
                        const uint32_t w = size[0], h = size[1];
                        std::vector<uint32_t> img((size_t)w * h), plain, now, shared;
                        for (uint32_t i = 0; i < img.size(); ++i) {
                            const uint32_t x = i % w, y = i / w, noise = random();
                            const uint32_t alpha[5] = {0x80, 0, noise & 0x80, (noise >> 3) & 0xFF, x * 0x80 / w};
                            img[i] = kind == 2 ? px((x / 3 & 1) * 200, (y / 3 & 1) * 90, 40, alpha[kind])
                                               : (noise & 0x3F3F3F) + px(x * 2 & 127, y * 3 & 127, 60, alpha[kind]);
                        }
                        ++images;
                        texup_reference::downsample2x(img.data(), w, h, plain);
                        downsample2x(img.data(), w, h, now);
                        mipDiffer += plain != now;
                        texup_reference::smoothUpscale(img.data(), w, h, factor, wrap & 1, wrap & 2, plain);
                        upscale(img.data(), w, h, factor, Algo::Smooth, wrap & 1, wrap & 2, now);
                        smoothDiffer += plain != now;
                        upscale(img.data(), w, h, factor, Algo::Smooth, wrap & 1, wrap & 2, shared, &share);
                        sharedDiffer += shared != now;
                        upscale(img.data(), w, h, factor, Algo::XBrz, wrap & 1, wrap & 2, now);
                        upscale(img.data(), w, h, factor, Algo::XBrz, wrap & 1, wrap & 2, shared, &share);
                        sharedDiffer += shared != now;
                    }
        std::printf("  %d images: smooth differs from the plain version in %d, shared from one thread in %d\n", images,
                    smoothDiffer, sharedDiffer);
        CHECK(smoothDiffer == 0, "the four-lane smooth upscale gives the pixels of the plain one");
        CHECK(mipDiffer == 0, "the box filter's short way gives the pixels of the long one");
        CHECK(sharedDiffer == 0, "an upscale shared over threads gives the pixels of one thread");

        std::atomic<bool> release{false};
        std::atomic<int> busy{0};
        for (int i = 0; i < 3; ++i)
            pool.submit([&] {
                ++busy;
                while (!release)
                    std::this_thread::yield();
            });
        while (busy < 3)
            std::this_thread::yield();
        std::vector<int> hits(100, 0);
        pool.shareRows(100, [&](uint32_t a, uint32_t b) {
            for (; a < b; ++a)
                ++hits[a];
        });
        CHECK(hits == std::vector<int>(100, 1), "rows are shared out while every worker is busy");
        release = true;
        bool thrown = false;
        try {
            pool.shareRows(100, [](uint32_t a, uint32_t) {
                if (a == 0)
                    throw std::bad_alloc();
            });
        } catch (const std::bad_alloc&) {
            thrown = true;
        }
        CHECK(thrown, "a failed part of shared work reaches the caller");
    }
    std::string in, out, algo = "auto";
    uint32_t factor = 2;
    bool wrap = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--file") && i + 1 < argc)
            in = argv[++i];
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc)
            out = argv[++i];
        else if (!std::strcmp(argv[i], "--algo") && i + 1 < argc)
            algo = argv[++i];
        else if (!std::strcmp(argv[i], "--factor") && i + 1 < argc)
            factor = (uint32_t)std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--wrap"))
            wrap = true;
    }
    if (!in.empty()) {
        std::vector<uint32_t> img, o;
        uint32_t w, h;
        if (!readImageFile(in, img, w, h)) {
            std::printf("cannot read %s\n", in.c_str());
            return 1;
        }
        const Algo a = algo == "xbrz"     ? Algo::XBrz
                       : algo == "smooth" ? Algo::Smooth
                                          : classify(analyse(img.data(), w, h));
        const auto t0 = std::chrono::steady_clock::now();
        upscale(img.data(), w, h, factor, a, wrap, wrap, o);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const Stats st = analyse(img.data(), w, h);
        std::printf("%ux%u -> %ux%u with %s in %.2f ms (colours %u, equal-neighbour %.2f)\n", w, h, w * factor,
                    h * factor, a == Algo::XBrz ? "xbrz" : "smooth", ms, st.uniqueColors, st.equalNeighbourFrac);
        if (!out.empty())
            writePngRGBA(out, o.data(), w * factor, h * factor);
        return 0;
    }

    // flat colour stays flat (both algorithms, 2x 4x 8x)
    for (Algo a : {Algo::XBrz, Algo::Smooth})
        for (uint32_t N : {2u, 4u, 8u}) {
            std::vector<uint32_t> src(8 * 8, px(10, 20, 30)), o;
            upscale(src.data(), 8, 8, N, a, false, false, o);
            bool ok = o.size() == (size_t)64 * N * N;
            for (uint32_t c : o)
                ok &= (c == px(10, 20, 30));
            char m[96];
            std::snprintf(m, sizeof(m), "flat colour preserved (%s %ux)", a == Algo::XBrz ? "xbrz" : "smooth", N);
            CHECK(ok, m);
        }
    // An all-zero GS alpha plane must not erase RGB during smooth upscaling.
    // Compare with the identical opaque image: its RGB must upscale identically.
    for (uint32_t N : {2u, 4u, 8u}) {
        std::vector<uint32_t> zero(8 * 8), opaque(8 * 8), a, b;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
                zero[y * 8 + x] = px(20 + x * 23, 30 + y * 19, 100 + x * 7, 0);
                opaque[y * 8 + x] = zero[y * 8 + x] | 0x80000000u;
            }
        upscale(zero.data(), 8, 8, N, Algo::Smooth, false, false, a);
        upscale(opaque.data(), 8, 8, N, Algo::Smooth, false, false, b);
        bool ok = a.size() == b.size();
        for (size_t i = 0; i < a.size(); ++i)
            ok &= (a[i] >> 24) == 0 && (a[i] & 0xffffffu) == (b[i] & 0xffffffu);
        CHECK(ok, "zero-alpha smooth upscale preserves RGB and keeps alpha zero");
    }
    // hard vertical edge (black | white): xBRZ keeps it exactly one hard edge, no new colours
    {
        std::vector<uint32_t> src(8 * 8), o;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                src[y * 8 + x] = x < 4 ? px(0, 0, 0) : px(255, 255, 255);
        upscale(src.data(), 8, 8, 4, Algo::XBrz, false, false, o);
        bool ok = true;
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                ok &= o[y * 32 + x] == (x < 16 ? px(0, 0, 0) : px(255, 255, 255));
        CHECK(ok, "xbrz keeps a straight edge hard");
    }
    // diagonal staircase gets smoothed (new intermediate colours appear) but stays inside the range
    {
        std::vector<uint32_t> src(16 * 16), o;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                src[y * 16 + x] = x > y ? px(255, 255, 255) : px(0, 0, 0);
        upscale(src.data(), 16, 16, 2, Algo::XBrz, false, false, o);
        int mid = 0;
        for (uint32_t c : o) {
            const uint32_t r = c & 255;
            if (r > 0 && r < 255)
                ++mid;
        }
        CHECK(mid > 0, "xbrz smooths a diagonal edge");
    }
    // alpha: transparent texel stays transparent, opaque stays opaque away from the edge; range stays 0..0x80
    {
        std::vector<uint32_t> src(8 * 8, px(200, 100, 50, 0x80)), o;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 4; ++x)
                src[y * 8 + x] = px(0, 0, 0, 0);
        for (Algo a : {Algo::XBrz, Algo::Smooth}) {
            upscale(src.data(), 8, 8, 4, a, false, false, o);
            uint32_t maxA = 0;
            for (uint32_t c : o)
                maxA = std::max(maxA, c >> 24);
            CHECK((o[16 * 32 + 0] >> 24) == 0 && (o[16 * 32 + 31] >> 24) == 0x80 && maxA <= 0x80,
                  a == Algo::XBrz ? "alpha edge preserved (xbrz)" : "alpha edge preserved (smooth)");
            // no dark fringe: colour of partially transparent edge texels comes from the opaque side
            bool fringe = false;
            for (uint32_t c : o)
                if ((c >> 24) > 0x20 && (c & 255) < 150)
                    fringe = true;
            CHECK(!fringe, a == Algo::XBrz ? "no colour fringe at alpha edge (xbrz)"
                                           : "no colour fringe at alpha edge (smooth)");
        }
    }
    // Mixed alpha with real colour under alpha 0 (Proc Texture 621, a ground texture the game draws opaque: 43 % of
    // its texels have alpha 0). The colour must come out as in the same image made opaque, not black.
    for (uint32_t N : {2u, 4u, 8u}) {
        for (int pattern = 0; pattern < 3; ++pattern) {
            std::vector<uint32_t> mixed(16 * 16), opaque(16 * 16), a, b;
            uint32_t seed = 99u + (uint32_t)pattern;
            for (uint32_t y = 0; y < 16; ++y)
                for (uint32_t x = 0; x < 16; ++x) {
                    seed = seed * 1664525u + 1013904223u;
                    const uint32_t rgb = px(60 + x * 9, 50 + y * 7, 40 + (x + y) * 3, 0);
                    uint32_t alpha = 0x80;
                    if (pattern == 0) // texel checker
                        alpha = ((x ^ y) & 1) ? 0x80 : 0;
                    else if (pattern == 1) // noisy, mostly low alpha, 45 % zero
                        alpha = (seed >> 24) < 115 ? 0 : (seed >> 25) & 0x7f;
                    else if (x >= 4 && x < 12 && y >= 4 && y < 12) // a solid transparent block
                        alpha = 0;
                    mixed[y * 16 + x] = rgb | (alpha << 24);
                    opaque[y * 16 + x] = rgb | 0x80000000u;
                }
            upscale(mixed.data(), 16, 16, N, Algo::Smooth, false, false, a);
            upscale(opaque.data(), 16, 16, N, Algo::Smooth, false, false, b);
            int worst = 0, worstInside = 0;
            double sum = 0;
            for (size_t i = 0; i < a.size(); ++i) {
                const uint32_t x = (uint32_t)(i % (16 * N)) / N, y = (uint32_t)(i / (16 * N)) / N;
                const bool inside = x >= 6 && x < 10 && y >= 6 && y < 10; // two texels from any alpha
                for (int c = 0; c < 24; c += 8) {
                    const int d = std::abs((int)((a[i] >> c) & 255) - (int)((b[i] >> c) & 255));
                    worst = std::max(worst, d);
                    if (inside)
                        worstInside = std::max(worstInside, d);
                    sum += d;
                }
            }
            const double mean = sum / (3.0 * (double)a.size());
            static const char* names[3] = {"texel checker", "noisy low alpha", "transparent block"};
            char m[160];
            std::snprintf(m, sizeof(m),
                          "colour under alpha 0 matches the opaque image (smooth %ux, %s: mean %.2f, max %d)", N,
                          names[pattern], mean, worst);
            CHECK(mean <= 4.5 && worst <= 32 && (pattern != 2 || worstInside <= 1), m);
        }
    }
    // xBRZ keeps the colour of transparent texels too: mostly alpha-0 texels over a colour gradient with scattered
    // opaque ones (a blend of two alpha-0 colours used to be black, as under WORLDCON 314 / 315)
    {
        std::vector<uint32_t> src(16 * 16), o;
        uint32_t seed = 7u;
        for (uint32_t y = 0; y < 16; ++y)
            for (uint32_t x = 0; x < 16; ++x) {
                seed = seed * 1664525u + 1013904223u;
                src[y * 16 + x] = px(40 + x * 12, 120, 40 + y * 12, (seed >> 24) < 38 ? 0x80 : 0);
            }
        upscale(src.data(), 16, 16, 4, Algo::XBrz, false, false, o);
        size_t black = 0;
        for (uint32_t c : o)
            black += ((c >> 8) & 255) != 120; // every source colour has green 120; black would be 0
        char m[96];
        std::snprintf(m, sizeof(m), "xbrz keeps colour under alpha 0 (%zu pixels lost it)", black);
        CHECK(black == 0, m);
    }
    // Cut-out edge: the colour under the transparent texels (white or green, not black) must not leak into visible
    // edge texels as a halo, in any channel or direction (alpha ramp and unsharp mask included).
    for (uint32_t under : {px(255, 255, 255, 0), px(0, 255, 0, 0), px(0, 0, 0, 0)})
        for (uint32_t N : {2u, 4u, 8u}) {
            std::vector<uint32_t> src(16 * 16), o;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x) {
                    const int dx = x - 8, dy = y - 8;
                    src[y * 16 + x] = dx * dx + dy * dy < 30 ? px(200, 100, 50, 0x80) : under; // a disc
                }
            upscale(src.data(), 16, 16, N, Algo::Smooth, false, false, o);
            int worst = 0;
            for (uint32_t c : o)
                if ((c >> 24) >= 8) {
                    worst = std::max(worst, std::abs((int)(c & 255) - 200));
                    worst = std::max(worst, std::abs((int)((c >> 8) & 255) - 100));
                    worst = std::max(worst, std::abs((int)((c >> 16) & 255) - 50));
                }
            char m[128];
            std::snprintf(m, sizeof(m), "no halo at a cut-out edge (smooth %ux, colour under %06x: max %d)", N,
                          under & 0xffffffu, worst);
            CHECK(worst <= 4, m);
        }
    // wrap: a tiling pattern upscaled with wrap is periodic
    {
        std::vector<uint32_t> src(8 * 8), o;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                src[y * 8 + x] = ((x ^ y) & 1) ? px(255, 0, 0) : px(0, 0, 255);
        upscale(src.data(), 8, 8, 2, Algo::Smooth, true, true, o);
        bool ok = true;
        for (int y = 0; y < 16; ++y)
            ok &= o[y * 16 + 0] != 0; // just exercise
        CHECK(ok, "smooth upscale with wrap runs");
    }
    // hash: content + size sensitive, stable
    {
        std::vector<uint32_t> a(16, 5), b(16, 5);
        b[7] = 6;
        CHECK(hashContent(a.data(), 4, 4) == hashContent(a.data(), 4, 4) &&
                  hashContent(a.data(), 4, 4) != hashContent(b.data(), 4, 4) &&
                  hashContent(a.data(), 4, 4) != hashContent(a.data(), 2, 8),
              "content hash stable and sensitive");
    }
    // PNG roundtrip (alpha 0x80 <-> 255)
    {
        std::vector<uint32_t> src(16 * 16), back;
        for (int i = 0; i < 256; ++i)
            src[i] = px(i, 255 - i, (i * 7) & 255, (uint32_t)(i % 129));
        const std::string path = "texup_roundtrip.png";
        uint32_t w = 0, h = 0;
        CHECK(writePngRGBA(path, src.data(), 16, 16) && readImageFile(path, back, w, h) && w == 16 && h == 16 &&
                  back == src,
              "PNG write/read round trip incl. alpha 0..0x80");
        std::remove(path.c_str());
    }
    // compressed PNG: real deflate (dynamic Huffman), exact round trip, RGB under alpha 0 preserved, much smaller than
    // raw
    {
        const uint32_t W = 256, H = 200;
        std::vector<uint32_t> src(W * H), back;
        uint32_t seed = 12345;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                seed = seed * 1664525u + 1013904223u;
                const bool flat = (x / 32 + y / 32) % 3 == 0;
                const uint32_t n = flat ? 0 : (seed >> 24) & 15;
                src[y * W + x] =
                    px((x + n) & 255, (y * 2 + n) & 255, ((x ^ y) + n) & 255,
                       (x < 64) ? 0u : (x < 128 ? 0x80u : (y & 0x7f))); // left quarter: alpha 0 with real colour
            }
        const std::string path = "texup_compressed.png";
        uint32_t w = 0, h = 0;
        const bool ok = writePngRGBA(path, src.data(), W, H) && readImageFile(path, back, w, h) && w == W && h == H;
        bool same = ok && back.size() == src.size();
        for (size_t i = 0; same && i < src.size(); ++i)
            same = (back[i] & 0x00FFFFFFu) == (src[i] & 0x00FFFFFFu) && (back[i] >> 24) == (src[i] >> 24);
        CHECK(same, "compressed PNG round trip is exact (RGB kept under alpha 0)");
        FILE* f = std::fopen(path.c_str(), "rb");
        long sz = 0;
        if (f) {
            std::fseek(f, 0, SEEK_END);
            sz = std::ftell(f);
            std::fclose(f);
        }
        std::printf("    %ux%u PNG: %ld bytes (raw %u)\n", W, H, sz, W * H * 4);
        CHECK(sz > 0 && sz < (long)(W * H * 4 * 7 / 10), "PNG dump is actually compressed");
        std::vector<uint32_t> flatImg(64 * 64, px(10, 20, 30, 0x80));
        CHECK(writePngRGBA(path, flatImg.data(), 64, 64) && readImageFile(path, back, w, h) && back == flatImg,
              "flat image (one symbol) round trip");
        std::remove(path.c_str());
    }
    // mips
    {
        std::vector<uint32_t> src(4 * 4, px(100, 100, 100)), o;
        downsample2x(src.data(), 4, 4, o);
        CHECK(o.size() == 4 && o[0] == px(100, 100, 100), "box mip");
    }
    std::printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
