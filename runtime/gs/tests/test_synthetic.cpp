// Synthetic GIF packet scenes rendered through gsr, saved to decomp/build/gs/ for visual inspection, with a few
// automatic pixel checks.
//   gsr_test_synthetic [--warp] [--scale N] [--out DIR]
// The WebGPU build (GSR_TEST_WEBGPU) skips (exit 77) without a hardware adapter unless --warp is given: WARP on the
// Windows Server CI runners loses the D3D12 device partway through.
#include "gsr/gsr.h"
#include "gsr/renderer_choice.h"
#include "gsr/scene_guide_camera.h"
#include "gs_mem.h"
#include "gs_solid_mirror.h"
#include "gs_texdecode.h"

#include <cmath>
#include <functional>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <filesystem>

using namespace gsr;

// ------------------------------------------------------------------------------------------------ GIF builder
struct Gif {
    std::vector<uint8_t> d;
    void qw(uint64_t lo, uint64_t hi) {
        const uint8_t* a = reinterpret_cast<const uint8_t*>(&lo);
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&hi);
        d.insert(d.end(), a, a + 8);
        d.insert(d.end(), b, b + 8);
    }
    void tag(uint32_t nloop, bool eop, bool pre, uint64_t prim, uint32_t flg, uint32_t nreg, uint64_t regs) {
        uint64_t lo = nloop | ((uint64_t)eop << 15) | ((uint64_t)pre << 46) | (prim << 47) | ((uint64_t)flg << 58) |
                      ((uint64_t)(nreg & 15) << 60);
        qw(lo, regs);
    }
    // A+D register writes
    void ad(const std::vector<std::pair<uint8_t, uint64_t>>& w) {
        tag((uint32_t)w.size(), true, false, 0, 0, 1, 0xE);
        for (auto& p : w)
            qw(p.second, p.first);
    }
    void image(const std::vector<uint8_t>& bytes) {
        const uint32_t n = (uint32_t)((bytes.size() + 15) / 16);
        tag(n, true, false, 0, 2, 0, 0);
        const size_t at = d.size();
        d.resize(at + (size_t)n * 16, 0);
        std::memcpy(d.data() + at, bytes.data(), bytes.size());
    }
};

static uint64_t fbits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

// register ids
enum : uint8_t {
    PRIM = 0x00,
    TEX0_1 = 0x06,
    CLAMP_1 = 0x08,
    TEX1_1 = 0x14,
    XYOFFSET_1 = 0x18,
    PRMODECONT = 0x1A,
    TEXA = 0x3B,
    FOGCOL = 0x3D,
    SCISSOR_1 = 0x40,
    ALPHA_1 = 0x42,
    COLCLAMP = 0x46,
    TEST_1 = 0x47,
    FRAME_1 = 0x4C,
    ZBUF_1 = 0x4E,
    BITBLTBUF = 0x50,
    TRXPOS = 0x51,
    TRXREG = 0x52,
    TRXDIR = 0x53,
    TEXFLUSH = 0x3F,
};

static uint64_t mkPrim(int type, int iip, int tme, int fge, int abe, int fst) {
    return type | (iip << 3) | (tme << 4) | (fge << 5) | (abe << 6) | (fst << 8);
}
static uint64_t mkTex0(uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th, uint32_t tcc, uint32_t tfx,
                       uint32_t cbp, uint32_t cpsm, uint32_t csm, uint32_t csa, uint32_t cld) {
    return tbp | ((uint64_t)tbw << 14) | ((uint64_t)psm << 20) | ((uint64_t)tw << 26) | ((uint64_t)th << 30) |
           ((uint64_t)tcc << 34) | ((uint64_t)tfx << 35) | ((uint64_t)cbp << 37) | ((uint64_t)cpsm << 51) |
           ((uint64_t)csm << 55) | ((uint64_t)csa << 56) | ((uint64_t)cld << 61);
}
static uint64_t mkTest(int ate, int atst, int aref, int afail, int date, int datm, int zte, int ztst) {
    return ate | (atst << 1) | (aref << 4) | (afail << 12) | (date << 14) | (datm << 15) | (zte << 16) |
           ((uint64_t)ztst << 17);
}
static uint64_t mkAlpha(int a, int b, int c, int d, int fix) {
    return a | (b << 2) | (c << 4) | (d << 6) | ((uint64_t)fix << 32);
}
static const uint64_t kOfs = (2048ull << 4) | ((2048ull << 4) << 32);

static uint64_t xy(float x, float y) {
    return (uint64_t)(uint16_t)(int)((x + 2048.0f) * 16.0f) | ((uint64_t)(uint16_t)(int)((y + 2048.0f) * 16.0f) << 32);
}

// untextured / textured sprite, optional UV
static void sprite(Gif& g, float x0, float y0, float x1, float y1, uint8_t r, uint8_t gg, uint8_t b, uint8_t a,
                   uint32_t z, int prim, float u0 = 0, float v0 = 0, float u1 = 0, float v1 = 0) {
    // PRIM + (UV, RGBAQ, XYZ2) x2 ; NREG=3: UV(3) RGBAQ(1) XYZ2(5)
    g.tag(2, true, true, (uint64_t)prim, 0, 3, 0x513);
    g.qw((uint64_t)(uint32_t)(u0 * 16) | ((uint64_t)(uint32_t)(v0 * 16) << 32), 0);
    g.qw(r | ((uint64_t)gg << 32), b | ((uint64_t)a << 32));
    g.qw(xy(x0, y0), z);
    g.qw((uint64_t)(uint32_t)(u1 * 16) | ((uint64_t)(uint32_t)(v1 * 16) << 32), 0);
    g.qw(r | ((uint64_t)gg << 32), b | ((uint64_t)a << 32));
    g.qw(xy(x1, y1), z);
}

static uint32_t swap34(uint32_t i) {
    return (i & ~0x18u) | ((i & 8u) << 1) | ((i & 0x10u) >> 1);
}

static void uploadImage(Gif& g, uint32_t dbp, uint32_t dbw, uint32_t dpsm, uint32_t x, uint32_t y, uint32_t w,
                        uint32_t h, const std::vector<uint8_t>& bytes) {
    g.ad({{BITBLTBUF, ((uint64_t)dbp << 32) | ((uint64_t)dbw << 48) | ((uint64_t)dpsm << 56)},
          {TRXPOS, ((uint64_t)x << 32) | ((uint64_t)y << 48)},
          {TRXREG, w | ((uint64_t)h << 32)},
          {TRXDIR, 0}});
    g.image(bytes);
}

// ------------------------------------------------------------------------------------------------
static int g_fail = 0, g_checks = 0;
static void expectPixel(const Image& img, int x, int y, int r, int g, int b, int tol, const char* what) {
    ++g_checks;
    const uint8_t* p = &img.rgba[((size_t)y * img.width + x) * 4];
    const bool ok = std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
    std::printf("  [%s] %-34s at (%3d,%3d) got (%3d,%3d,%3d) want (%3d,%3d,%3d)\n", ok ? "ok" : "FAIL", what, x, y,
                p[0], p[1], p[2], r, g, b);
    if (!ok)
        ++g_fail;
}
static void expectTrue(bool v, const char* what) {
    ++g_checks;
    std::printf("  [%s] %s\n", v ? "ok" : "FAIL", what);
    if (!v)
        ++g_fail;
}

static void wrappedTriangleTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    expectTrue(bool(gs), "wrapped triangle test renderer");
    if (!gs)
        return;

    constexpr uint32_t fbw = 8, texture = 0x2000;
    Gif g;
    uploadImage(g, texture, 1, 0, 0, 0, 8, 8, std::vector<uint8_t>(8 * 8 * 4, 0xff));
    g.ad({{FRAME_1, uint64_t(fbw) << 16},
          {ZBUF_1, 0x80 | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, (511ull << 16) | (511ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {FOGCOL, 0xffffff},
          {TEX0_1, mkTex0(texture, 1, 0, 3, 3, 0, 1, 0, 0, 0, 0, 0)}});
    sprite(g, 0, 0, 512, 512, 0, 0, 0, 0x80, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
    g.tag(6, true, true, mkPrim(3, 0, 1, 1, 0, 0), 0, 4, 0x5a12);
    for (const auto p : {std::pair{-1700, 140}, {1180, 140}, {1150, 280}, {8, 8}, {64, 8}, {8, 64}}) {
        g.qw(fbits(0.5f) | (fbits(0.5f) << 32), fbits(1.0f));
        g.qw(0x80ull | (0x80ull << 32), 0x80ull | (0x80ull << 32));
        g.qw(0, 0xffull << 36);
        g.qw(xy(float(p.first), float(p.second)), 0x400000);
    }
    gs->submitGifPacket(GifPath::Path1, g.d.data(), uint32_t(g.d.size()));
    gs->flushToMemory();
    expectTrue((gs->readVram(0, 0, fbw, 256, 165) & 0xffffff) == 0, "wrapped triangle leaves the frame clear");
    expectTrue((gs->readVram(0, 0, fbw, 16, 16) & 0xffffff) == 0xffffff, "ordinary fogged triangle is visible");
}

// ------------------------------------------------------------------------------------------------
// Regression: two textured sprites that tile a surface but leave a <2 px gap (Drakan menu background: 170..340.625 and
// 342..512). Real GS leaves the gap pixels untouched; with Config::fixSpriteSeams (default) the second sprite is
// extended. Also checks the plain GS coverage rules (pixel centres inside [x0,x1)) for exactly adjacent sprites.
static void seamTest(Config cfg, bool fix, const std::string& outDir) {
    cfg.fixSpriteSeams = fix;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        std::printf("seam test: renderer creation failed\n");
        return;
    }
    std::printf("seam test (fixSpriteSeams=%d, scale %u)\n", fix ? 1 : 0, cfg.scale);
    const uint32_t FBW = 10, TA = 0x2000, TB = 0x2100;
    Gif g;
    g.ad({{FRAME_1, ((uint64_t)FBW << 16)},
          {ZBUF_1, 140ull | (1ull << 32)}, // ZMSK: no depth writes
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 639ull << 16 | (447ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {TEXA, 0x80 | (0x80ull << 32)}});
    g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
    g.tag(2, true, false, 0, 0, 2, 0x51);
    g.qw(0, 0x80ull << 32);
    g.qw(xy(0, 0), 0);
    g.qw(0, 0x80ull << 32);
    g.qw(xy(640, 448), 0);
    auto solid = [&](uint32_t tbp, uint32_t rgba) {
        std::vector<uint8_t> t(64 * 64 * 4);
        for (size_t i = 0; i < t.size(); i += 4)
            std::memcpy(&t[i], &rgba, 4);
        uploadImage(g, tbp, 1, 0, 0, 0, 64, 64, t);
    };
    solid(TA, 0x800000FFu); // red
    solid(TB, 0x80FF0000u); // blue
    g.ad({{TEX1_1, 0}, {CLAMP_1, 1}, {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
    auto spr = [&](uint32_t tbp, float x0, float x1, float y0, float y1) {
        g.ad({{TEX0_1, mkTex0(tbp, 1, 0, 6, 6, 1, 1, 0, 0, 0, 0, 0)}});
        sprite(g, x0, y0, x1, y1, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 64, 64);
    };
    spr(TA, 8, 40.625f, 8, 72); // covers pixels 8..40
    spr(TB, 42, 80, 8, 72);     // covers pixels 42..79 (gap: pixel 41)
    spr(TA, 100, 132, 8, 72);   // exactly adjacent pair: 100..131 | 132..163
    spr(TB, 132, 164, 8, 72);
    spr(TA, 8, 40, 100, 132); // vertical pair with a 1.5 px gap: A rows 100..131, B rows 133.5..
    spr(TB, 8, 40, 133.5f, 168);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    gs->writePriv(0x12000000, 1);
    gs->writePriv(0x12000070, ((uint64_t)FBW << 9));
    gs->writePriv(0x12000080, (639ull * 4 + 3) << 32 | (447ull << 44) | (3ull << 23));
    gs->vsync(true);
    Image img;
    if (!gs->captureDisplay(img)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    const int S = (int)cfg.scale;
    auto at = [&](float x, float y) { return std::pair<int, int>((int)(x * S), (int)(y * S)); };
    auto E = [&](float x, float y, int r, int gg, int b, const char* what) {
        auto p = at(x, y);
        expectPixel(img, p.first, p.second, r, gg, b, 3, what);
    };
    E(40.25f, 40, 255, 0, 0, "sprite A last covered pixel (40)");
    E(42.1f, 40, 0, 0, 255, "sprite B first pixel (42)");
    if (fix)
        E(41.25f, 40, 0, 0, 255, "gap pixel 41 closed by extending B");
    else
        E(41.25f, 40, 0, 0, 0, "gap pixel 41 untouched (GS behaviour)");
    if (fix)
        E(41.0f + 0.05f, 40, 0, 0, 255, "gap closed at its left edge");
    E(131.25f, 40, 255, 0, 0, "adjacent pair: last pixel of left sprite");
    E(132.25f, 40, 0, 0, 255, "adjacent pair: first pixel of right sprite");
    E(20, 131.25f, 255, 0, 0, "vertical pair: last row of upper sprite");
    if (fix)
        E(20, 132.25f, 0, 0, 255, "vertical gap row closed");
    else
        E(20, 132.25f, 0, 0, 0, "vertical gap row untouched (GS behaviour)");
    E(20, 134.25f, 0, 0, 255, "vertical pair: first row of lower sprite");
    writePng((outDir + "\\seam_test_fix" + (fix ? "1" : "0") + "_s" + std::to_string(cfg.scale) + ".png").c_str(), img);
}

// ------------------------------------------------------------------------------------------------
// Regression: Drakan loading screen fade (full-screen textured sprite, T8 + CT32 CLUT with palette alpha 0x7F, vertex
// colour 0, alpha 0x80, ALPHA = (Cs-Cd)*As+Cd, COLCLAMP = 0 (wrap)). Expect the destination to be darkened to ~0, not
// wrapped around.
static void fadeTest(Config cfg, const std::string& outDir) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("fade test (scale %u)\n", cfg.scale);
    const uint32_t FBW = 8, CBP = 0x2600, TBP = 0x2700;
    Gif g;
    g.ad({{FRAME_1, ((uint64_t)FBW << 16)},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 511ull << 16 | (511ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {COLCLAMP, 0},
          {PRMODECONT, 1},
          {TEXA, 0x80 | (0x80ull << 32)}});
    g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
    // clear with (100,110,130)
    g.tag(2, true, false, 0, 0, 2, 0x51);
    g.qw(100 | (110ull << 32), 130 | (0x80ull << 32));
    g.qw(xy(0, 0), 0);
    g.qw(100 | (110ull << 32), 130 | (0x80ull << 32));
    g.qw(xy(512, 512), 0);
    // palette (CT32 16x16 raster) all (255,254,255,0x7F), indices 0
    std::vector<uint8_t> pal(1024), idx(32 * 32, 0);
    for (int i = 0; i < 256; ++i) {
        pal[i * 4] = 255;
        pal[i * 4 + 1] = 254;
        pal[i * 4 + 2] = 255;
        pal[i * 4 + 3] = 0x7F;
    }
    uploadImage(g, CBP, 1, 0, 0, 0, 16, 16, pal);
    uploadImage(g, TBP, 1, 0x13, 0, 0, 32, 32, idx);
    g.ad({{TEX1_1, 0x60 | (0xED0ull << 32)},
          {CLAMP_1, 5},
          {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)},
          {TEST_1, mkTest(1, 6, 2, 0, 0, 0, 0, 1)},
          {TEX0_1, mkTex0(TBP, 1, 0x13, 5, 5, 1, 0, CBP, 0, 0, 0, 1)},
          {PRIM, mkPrim(6, 1, 1, 1, 1, 0)}});
    // STQ sprite: ST, RGBAQ, XYZ2 per vertex
    for (int rep = 0; rep < 3; ++rep) // the game draws the same full-screen sprite three times in one batch
    {
        g.tag(2, true, false, 0, 0, 3, 0x512);
        g.qw(fbits(0.0156f) | (fbits(0.9844f) << 32), fbits(1.0f));
        g.qw(0 | (0ull << 32), 0 | (0x80ull << 32));
        g.qw(xy(0, 0), 0);
        g.qw(fbits(1.0156f) | (fbits(-0.0156f) << 32), fbits(1.0f));
        g.qw(0 | (0ull << 32), 0 | (0x80ull << 32));
        g.qw(xy(512, 512), 0);
    }
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    gs->writePriv(0x12000000, 1);
    gs->writePriv(0x12000070, ((uint64_t)FBW << 9));
    gs->writePriv(0x12000080, (511ull * 4 + 3) << 32 | (511ull << 44) | (3ull << 23));
    gs->vsync(true);
    Image img;
    if (!gs->captureDisplay(img)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    const int S = (int)cfg.scale;
    expectPixel(img, 100 * S, 100 * S, 0, 0, 0, 2, "faded to black (palette alpha 0x7F, wrap blend)");
    expectPixel(img, 400 * S, 300 * S, 0, 0, 0, 2, "faded to black (2)");
    writePng((outDir + "\fade_test.png").c_str(), img);
}

// ------------------------------------------------------------------------------------------------
// Texture decode regression for every texture / CLUT format (formats the game itself does not use are only covered
// here): data is uploaded with an IMAGE transfer, sampled once, and the decoded level 0 (Config::onTexture) is compared
// with an independent reference computed from the raster data.
static void texFormatTests(Config cfg) {
    std::vector<std::vector<uint32_t>> dec;
    std::vector<TextureEvent> evs;
    cfg.onTexture = [&](const TextureEvent& e) {
        evs.push_back(e);
        std::vector<uint32_t> all;
        for (uint32_t l = 0; l < e.mipLevels && l < 7; ++l)
            all.insert(all.end(), e.level[l], e.level[l] + (size_t)e.levelW[l] * e.levelH[l]);
        dec.push_back(std::move(all));
    };
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("texture format tests\n");
    auto ex16 = [](uint32_t v, uint64_t texa) {
        const uint32_t ta0 = texa & 0xFF, ta1 = (texa >> 32) & 0xFF;
        uint32_t a = (v & 0x8000) ? ta1 : ta0;
        if (((texa >> 15) & 1) && (v & 0x7FFF) == 0)
            a = 0;
        return ((v & 31) << 3) | (((v >> 5) & 31) << 11) | (((v >> 10) & 31) << 19) | (a << 24);
    };
    uint32_t nextBase = 0x1000;
    auto alloc = [&](uint32_t blocks) {
        const uint32_t r = nextBase;
        nextBase += (blocks + 31) & ~31u;
        return r;
    };
    uint32_t rs = 12345;
    auto rnd = [&]() {
        rs = rs * 1664525u + 1013904223u;
        return rs >> 8;
    };

    auto setup = [&]() {
        Gif g;
        g.ad({{FRAME_1, (1ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | (63ull << 48)},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1}});
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    };
    setup();

    // draws one sprite sampling `tex0` (texture w x h); `pre` runs first (uploads); returns the concatenated decoded
    // levels
    auto run = [&](const std::string& name, const std::function<void(Gif&)>& pre, uint64_t tex0, uint32_t w, uint32_t h,
                   uint64_t tex1, uint64_t miptbp1, const std::vector<uint32_t>& expect, uint64_t texa) {
        evs.clear();
        dec.clear();
        Gif gg;
        gg.ad({{TEXA, texa}});
        pre(gg);
        gg.ad({{TEX1_1, tex1},
               {CLAMP_1, 0},
               {0x34 /* MIPTBP1_1 */, miptbp1},
               {TEX0_1, tex0},
               {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
        sprite(gg, 0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, (float)w, (float)h);
        gs->submitGifPacket(GifPath::Path3, gg.d.data(), (uint32_t)gg.d.size());
        gs->vsync(false);
        bool ok = !dec.empty() && dec.back().size() == expect.size();
        size_t bad = 0, first = 0;
        if (ok)
            for (size_t i = 0; i < expect.size(); ++i)
                if (dec.back()[i] != expect[i]) {
                    if (!bad++)
                        first = i;
                }
        ok = ok && bad == 0;
        ++g_checks;
        if (!ok) {
            ++g_fail;
            std::printf("  [FAIL] %-44s %zu texels differ (first %zu got %08x want %08x)%s\n", name.c_str(), bad, first,
                        (dec.empty() || dec.back().size() <= first) ? 0u : dec.back()[first],
                        first < expect.size() ? expect[first] : 0u, dec.empty() ? " [no decode event]" : "");
        } else
            std::printf("  [ok] %s\n", name.c_str());
    };

    const uint32_t W = 32, H = 16;
    std::vector<uint32_t> pal32(256);
    for (auto& c : pal32)
        c = rnd() | (rnd() << 24);
    std::vector<uint8_t> palRaster(1024); // CT32 16x16 raster, entry j at raster swap34(j) (what the game uploads)
    for (uint32_t j = 0; j < 256; ++j)
        std::memcpy(&palRaster[swap34(j) * 4], &pal32[j], 4);

    { // T8 + CT32 CLUT, CSM1
        const uint32_t tbp = alloc(64), cbp = alloc(8);
        std::vector<uint8_t> idx(W * H);
        std::vector<uint32_t> ex(W * H);
        for (size_t i = 0; i < idx.size(); ++i) {
            idx[i] = (uint8_t)rnd();
            ex[i] = pal32[idx[i]];
        }
        run(
            "T8 + CT32 CLUT, CSM1 (bit3/4 swap)",
            [&](Gif& q) {
                uploadImage(q, cbp, 1, 0, 0, 0, 16, 16, palRaster);
                uploadImage(q, tbp, 1, 0x13, 0, 0, W, H, idx);
            },
            mkTex0(tbp, 1, 0x13, 5, 4, 1, 1, cbp, 0, 0, 0, 1), W, H, 0, 0, ex, 0);
    }
    { // T8 + CT16 CLUT with TEXA
        const uint32_t tbp = alloc(64), cbp = alloc(8);
        std::vector<uint16_t> pal16(256);
        for (auto& c : pal16)
            c = (uint16_t)rnd();
        pal16[7] = 0;
        std::vector<uint8_t> praster(512);
        for (uint32_t j = 0; j < 256; ++j)
            std::memcpy(&praster[swap34(j) * 2], &pal16[j], 2);
        std::vector<uint8_t> idx(W * H);
        std::vector<uint32_t> ex(W * H);
        const uint64_t texa = 0x20 | (1ull << 15) | (0x70ull << 32);
        for (size_t i = 0; i < idx.size(); ++i) {
            idx[i] = (uint8_t)(i < 8 ? 7 : rnd());
            ex[i] = ex16(pal16[idx[i]], texa);
        }
        run(
            "T8 + CT16 CLUT, TEXA TA0/TA1/AEM",
            [&](Gif& q) {
                uploadImage(q, cbp, 1, 2, 0, 0, 16, 16, praster);
                uploadImage(q, tbp, 1, 0x13, 0, 0, W, H, idx);
            },
            mkTex0(tbp, 1, 0x13, 5, 4, 1, 1, cbp, 2, 0, 0, 1), W, H, 0, 0, ex, texa);
    }
    { // T4 + CT32 CLUT, CSA 0 and CSA 5
        const uint32_t tbp = alloc(64), cbp0 = alloc(8), cbp5 = alloc(8);
        std::vector<uint32_t> p0(16), p5(16);
        for (auto& c : p0)
            c = rnd() | (rnd() << 24);
        for (auto& c : p5)
            c = rnd() | (rnd() << 24);
        std::vector<uint8_t> d0(64), d5(64);
        std::memcpy(d0.data(), p0.data(), 64);
        std::memcpy(d5.data(), p5.data(), 64);
        std::vector<uint8_t> idx(W * H / 2, 0);
        std::vector<uint32_t> ex0(W * H), ex5(W * H);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            const uint32_t v = rnd() & 15;
            idx[i / 2] = (uint8_t)((i & 1) ? (idx[i / 2] | (v << 4)) : v);
            ex0[i] = p0[v];
            ex5[i] = p5[v];
        }
        run(
            "T4 + CT32 CLUT, CSA 0",
            [&](Gif& q) {
                uploadImage(q, cbp0, 1, 0, 0, 0, 8, 2, d0);
                uploadImage(q, cbp5, 1, 0, 0, 0, 8, 2, d5);
                uploadImage(q, tbp, 1, 0x14, 0, 0, W, H, idx);
            },
            mkTex0(tbp, 1, 0x14, 5, 4, 1, 1, cbp0, 0, 0, 0, 1), W, H, 0, 0, ex0, 0);
        run(
            "T4 + CT32 CLUT, CSA 5 (CLD=1 reload)", [&](Gif&) {}, mkTex0(tbp, 1, 0x14, 5, 4, 1, 1, cbp5, 0, 0, 5, 1), W,
            H, 0, 0, ex5, 0);
    }
    { // T4 + CT16 CLUT
        const uint32_t tbp = alloc(64), cbp = alloc(8);
        std::vector<uint16_t> p(16);
        for (auto& c : p)
            c = (uint16_t)rnd();
        std::vector<uint8_t> d(32);
        std::memcpy(d.data(), p.data(), 32);
        std::vector<uint8_t> idx(W * H / 2, 0);
        std::vector<uint32_t> ex(W * H);
        const uint64_t texa = 0x40 | (0x80ull << 32);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            const uint32_t v = rnd() & 15;
            idx[i / 2] = (uint8_t)((i & 1) ? (idx[i / 2] | (v << 4)) : v);
            ex[i] = ex16(p[v], texa);
        }
        run(
            "T4 + CT16 CLUT (16x1), TEXA",
            [&](Gif& q) {
                uploadImage(q, cbp, 1, 2, 0, 0, 16, 1, d);
                uploadImage(q, tbp, 1, 0x14, 0, 0, W, H, idx);
            },
            mkTex0(tbp, 1, 0x14, 5, 4, 1, 1, cbp, 2, 0, 0, 1), W, H, 0, 0, ex, texa);
    }
    { // T8H / T4HL / T4HH read the upper byte / nibbles of CT32 pixels
        const uint32_t tbp = alloc(64), cbp = alloc(8);
        std::vector<uint8_t> pix(W * H * 4);
        std::vector<uint32_t> ex8(W * H), exl(W * H), exh(W * H);
        std::vector<uint32_t> p4(16);
        for (auto& c : p4)
            c = rnd() | (rnd() << 24);
        std::vector<uint8_t> d4(64);
        std::memcpy(d4.data(), p4.data(), 64);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            const uint32_t hi = rnd() & 0xFF, lo = rnd() & 0xFFFFFF;
            const uint32_t v = (hi << 24) | lo;
            std::memcpy(&pix[i * 4], &v, 4);
            ex8[i] = pal32[hi];
            exl[i] = p4[hi & 15];
            exh[i] = p4[(hi >> 4) & 15];
        }
        run(
            "T8H (bits 24-31 of CT32) + CT32 CLUT",
            [&](Gif& q) {
                uploadImage(q, cbp, 1, 0, 0, 0, 16, 16, palRaster);
                uploadImage(q, tbp, 1, 0, 0, 0, W, H, pix);
            },
            mkTex0(tbp, 1, 0x1B, 5, 4, 1, 1, cbp, 0, 0, 0, 1), W, H, 0, 0, ex8, 0);
        run(
            "T4HL (bits 24-27) + CT32 CLUT", [&](Gif& q) { uploadImage(q, cbp, 1, 0, 0, 0, 8, 2, d4); },
            mkTex0(tbp, 1, 0x24, 5, 4, 1, 1, cbp, 0, 0, 0, 1), W, H, 0, 0, exl, 0);
        run(
            "T4HH (bits 28-31) + CT32 CLUT", [&](Gif&) {}, mkTex0(tbp, 1, 0x2C, 5, 4, 1, 1, cbp, 0, 0, 0, 0), W, H, 0,
            0, exh, 0);
    }
    { // CT24 with TEXA
        const uint32_t tbp = alloc(64);
        std::vector<uint8_t> d(W * H * 3);
        std::vector<uint32_t> ex(W * H);
        const uint64_t texa = 0x55 | (1ull << 15);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            const uint32_t v = (i < 5) ? 0 : (rnd() & 0xFFFFFF);
            d[i * 3] = (uint8_t)v;
            d[i * 3 + 1] = (uint8_t)(v >> 8);
            d[i * 3 + 2] = (uint8_t)(v >> 16);
            ex[i] = v | ((v == 0 ? 0u : 0x55u) << 24);
        }
        run(
            "CT24, TEXA TA0 + AEM", [&](Gif& q) { uploadImage(q, tbp, 1, 1, 0, 0, W, H, d); },
            mkTex0(tbp, 1, 1, 5, 4, 1, 1, 0, 0, 0, 0, 0), W, H, 0, 0, ex, texa);
    }
    for (uint32_t psm : {2u, 10u}) { // CT16 / CT16S
        const uint32_t tbp = alloc(64);
        std::vector<uint8_t> d(W * H * 2);
        std::vector<uint32_t> ex(W * H);
        const uint64_t texa = 0x10 | (0xF0ull << 32);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            const uint16_t v = (uint16_t)rnd();
            std::memcpy(&d[i * 2], &v, 2);
            ex[i] = ex16(v, texa);
        }
        run(
            psm == 2 ? "CT16, TEXA TA0/TA1" : "CT16S, TEXA TA0/TA1",
            [&](Gif& q) { uploadImage(q, tbp, 1, psm, 0, 0, W, H, d); }, mkTex0(tbp, 1, psm, 5, 4, 1, 1, 0, 0, 0, 0, 0),
            W, H, 0, 0, ex, texa);
    }
    { // T8 + CT32 CLUT in CSM2: linear 256 x 1 row, CBW/COU/COV from TEXCLUT, no bit3/4 swap
        const uint32_t tbp = alloc(64), cbp = alloc(16);
        std::vector<uint8_t> row(1024);
        std::memcpy(row.data(), pal32.data(), 1024);
        std::vector<uint8_t> idx(W * H);
        std::vector<uint32_t> ex(W * H);
        for (size_t i = 0; i < idx.size(); ++i) {
            idx[i] = (uint8_t)rnd();
            ex[i] = pal32[idx[i]];
        }
        run(
            "T8 + CT32 CLUT, CSM2 (256x1 row)",
            [&](Gif& q) {
                uploadImage(q, cbp, 4, 0, 0, 0, 256, 1, row);
                uploadImage(q, tbp, 1, 0x13, 0, 0, W, H, idx);
                q.ad({{0x1C /* TEXCLUT */, 4ull}});
            },
            mkTex0(tbp, 1, 0x13, 5, 4, 1, 1, cbp, 0, 1, 0, 1), W, H, 0, 0, ex, 0);
    }
    { // mip chain: level 1 from MIPTBP1 (level 0 + level 1 compared)
        const uint32_t tbp = alloc(64), t1 = alloc(64), cbp = alloc(8);
        std::vector<uint8_t> i0(W * H), i1((W / 2) * (H / 2));
        std::vector<uint32_t> ex;
        for (auto& v : i0)
            v = (uint8_t)rnd();
        for (auto& v : i1)
            v = (uint8_t)rnd();
        for (auto v : i0)
            ex.push_back(pal32[v]);
        for (auto v : i1)
            ex.push_back(pal32[v]);
        run(
            "T8 mip level 1 via MIPTBP1",
            [&](Gif& q) {
                uploadImage(q, cbp, 1, 0, 0, 0, 16, 16, palRaster);
                uploadImage(q, tbp, 1, 0x13, 0, 0, W, H, i0);
                uploadImage(q, t1, 1, 0x13, 0, 0, W / 2, H / 2, i1);
            },
            mkTex0(tbp, 1, 0x13, 5, 4, 1, 1, cbp, 0, 0, 0, 1), W, H, 0x60 | (1ull << 2) | (4ull << 6),
            (uint64_t)t1 | (1ull << 14), ex, 0);
    }
}

// ------------------------------------------------------------------------------------------------
// Render target sampled as a texture in another format: a CT32 target read as CT24 gets alpha = TEXA.TA0 (not the
// stored alpha).
static void rtAlphaTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("render-target-as-texture alpha test (scale %u)\n", cfg.scale);
    Gif g;
    g.ad({{FRAME_1, (1ull << 16)},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 63ull << 16 | (63ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {TEXA, 0x40}});
    g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
    g.tag(2, true, false, 0, 0, 2, 0x51); // red, alpha 0x80, into FBP 0
    g.qw(255 | (0ull << 32), 0 | (0x80ull << 32));
    g.qw(xy(0, 0), 0);
    g.qw(255 | (0ull << 32), 0 | (0x80ull << 32));
    g.qw(xy(64, 64), 0);
    g.ad({{FRAME_1, 0x20ull | (1ull << 16)}}); // second target at page 0x20, cleared to black
    g.tag(2, true, false, 0, 0, 2, 0x51);
    g.qw(0, 0x80ull << 32);
    g.qw(xy(0, 0), 0);
    g.qw(0, 0x80ull << 32);
    g.qw(xy(64, 64), 0);
    g.ad({{TEX1_1, 0},
          {CLAMP_1, 0},
          {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)},
          {TEX0_1, mkTex0(0, 1, 1, 6, 6, 1, 1, 0, 0, 0, 0, 0)},
          {PRIM, mkPrim(6, 0, 1, 0, 1, 1)}}); // CT24, TCC, DECAL, ABE, FST
    sprite(g, 0, 0, 64, 64, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 1, 1), 0, 0, 64, 64);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    gs->writePriv(0x12000000, 1);
    gs->writePriv(0x12000070, 0x20ull | (1ull << 9));
    gs->writePriv(0x12000080, (63ull * 4 + 3) << 32 | (63ull << 44) | (3ull << 23));
    gs->vsync(true);
    Image img;
    if (!gs->captureDisplay(img)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    expectPixel(img, 20 * (int)cfg.scale, 20 * (int)cfg.scale, 127, 0, 0, 3,
                "CT32 RT sampled as CT24: alpha = TA0 (0x40 -> half)");
}

// Authored font atlases must replace native texels on the very first draw,
// even with automatic texture upscaling disabled or after a cache recreation.
static void savePreviewTest(Config cfg, const std::string& outDir) {
    cfg.textureUpscale = 1;
    cfg.textureUpscaleSync = true;
    cfg.textureReplace = false;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    Image last;
    float aspect = 0;
    expectTrue(!gs->captureLastGameplay(last, aspect), "no save preview before a completed gameplay frame");
    std::vector<uint32_t> native(128 * 128, 0x800000dcu);
    const auto hash = textureContentHash(native.data(), 128, 128);
    auto draw = [&] {
        Gif g;
        g.ad({{FRAME_1, 1ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        std::vector<uint8_t> raw(native.size() * 4);
        std::memcpy(raw.data(), native.data(), raw.size());
        uploadImage(g, 0x2000, 2, 0, 0, 0, 128, 128, raw);
        g.ad({{TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 2, 0, 7, 7, 1, 1, 0, 0, 0, 0, 1)}});
        sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 128, 128);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        expectTrue(gs->captureFramebuffer(0, 1, 0, 64, 64, image), "capture save preview fixture");
        return image;
    };
    auto image = draw();
    expectPixel(image, 20 * cfg.scale, 10 * cfg.scale, 220, 0, 0, 1, "legacy save keeps native thumbnail");
    Image companion;
    companion.width = companion.height = 1024;
    companion.rgba.resize(1024 * 1024 * 4);
    for (unsigned y = 0; y < 1024; ++y)
        for (unsigned x = 0; x < 1024; ++x) {
            auto* p = companion.rgba.data() + (size_t(y) * 1024 + x) * 4;
            p[y < 512 ? 1 : 2] = 255;
            p[3] = 255;
        }
    const auto path = outDir + "/save-companion.png";
    expectTrue(writePng(path.c_str(), companion), "write high resolution companion fixture");
    registerSavePreview(hash, path, false);
    image = draw();
    expectPixel(image, 20 * cfg.scale, 10 * cfg.scale, 0, 255, 0, 1,
                "late preview registration replaces cached native image");
    expectPixel(image, 20 * cfg.scale, 50 * cfg.scale, 0, 0, 255, 1,
                "high resolution preview preserves vertical orientation");
    registerSavePreview(hash, path, true);
    image = draw();
    expectPixel(image, 20 * cfg.scale, 10 * cfg.scale, 0, 0, 255, 1, "preview orientation updates cached replacement");
    registerSavePreview(hash, outDir + "/absent-companion.png", false);
    image = draw();
    expectPixel(image, 20 * cfg.scale, 10 * cfg.scale, 220, 0, 0, 1,
                "missing companion falls back to native thumbnail");
}
static void streamedReplacementTest(Config cfg, const std::string& outDir) {
    cfg.textureUpscale = 1;
    cfg.textureUpscaleSync = true;
    cfg.textureReplace = true;
    cfg.textureDir = outDir + "/streamed-pack";
    std::filesystem::create_directories(cfg.textureDir);
    std::vector<uint32_t> native(16, 0x800000ddu);
    const auto hash = textureContentHash(native.data(), 4, 4);
    char name[32];
    std::snprintf(name, sizeof(name), "/%016llx.png", (unsigned long long)hash);
    Image replacement;
    replacement.width = replacement.height = 16;
    replacement.rgba.resize(16 * 16 * 4);
    for (size_t i = 0; i < replacement.rgba.size(); i += 4) {
        replacement.rgba[i + 1] = 255;
        replacement.rgba[i + 3] = 255;
    }
    expectTrue(writePng((cfg.textureDir + name).c_str(), replacement), "write exact fixture replacement");
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    uint32_t format = 0x13;
    auto draw = [&](uint32_t color) {
        Gif g;
        g.ad({{FRAME_1, 1ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        std::vector<uint32_t> pixels(16, color);
        std::vector<uint8_t> raw(pixels.size() * 4);
        std::memcpy(raw.data(), pixels.data(), raw.size());
        if (format == 0x13) {
            std::vector<uint32_t> palette(256, color);
            std::vector<uint8_t> paletteBytes(1024);
            std::memcpy(paletteBytes.data(), palette.data(), 1024);
            uploadImage(g, 0x2100, 1, 0, 0, 0, 16, 16, paletteBytes);
            uploadImage(g, 0x2000, 1, 0x13, 0, 0, 4, 4, std::vector<uint8_t>(16, 0));
        } else
            uploadImage(g, 0x2000, 1, 0, 0, 0, 4, 4, raw);
        g.ad({{TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, format, 2, 2, 1, 1, 0x2100, 0, 0, 0, 1)}});
        sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 4, 4);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        expectTrue(gs->captureFramebuffer(0, 1, 0, 64, 64, image), "capture streamed texture");
        return image;
    };
    for (unsigned color = 1; color <= 4; ++color)
        draw(0x80000000u | color);
    expectTrue(gs->stats().texVolatile > 0, "reused slot became volatile");
    auto image = draw(native[0]);
    expectPixel(image, 20 * cfg.scale, 20 * cfg.scale, 0, 255, 0, 1, "exact HD replacement survives recycled slot");
    image = draw(0x80000077u);
    expectPixel(image, 20 * cfg.scale, 20 * cfg.scale, 119, 0, 0, 1, "unknown animated content keeps native pixels");
    gs->setTextureReplace(false);
    gs->vsync(false); // queued live settings apply at the frame boundary
    image = draw(native[0]);
    expectPixel(image, 20 * cfg.scale, 20 * cfg.scale, 221, 0, 0, 1, "HD toggle still disables exact replacement");
    gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    format = 0;
    for (unsigned color = 1; color <= 4; ++color)
        draw(0x80000000u | color);
    expectTrue(gs->stats().texVolatile > 0, "full-color effect control uses a volatile slot");
    image = draw(native[0]);
    expectPixel(image, 20 * cfg.scale, 20 * cfg.scale, 221, 0, 0, 1,
                "volatile full-color orb/effect masks retain native pixels");
}

static void inventoryFontShadowTest(Config cfg) {
    cfg.textureUpscale = 1;
    for (unsigned mode = 0; mode < 4; ++mode) {
        std::vector<uint32_t> native(16, 0x800000a0u + mode), atlas(64, 0x80ffffffu);
        const auto hash = textureContentHash(native.data(), 4, 4);
        registerRuntimeTexture(hash, 8, 8, atlas.data(), mode != 3);
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        gs->setHudScaleX(1);
        gs->setHudSize(1);
        gs->vsync(false);
        Gif g;
        g.ad({{FRAME_1, 8ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 511ull << 16 | 511ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
        sprite(g, 0, 0, 512, 512, 200, 200, 200, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        SceneGuideCamera camera{};
        camera.guiScreen = 21;
        gs->noteSceneCamera(camera);
        if (mode == 2) {
            camera.sourcePc = 0x139010u;
            gs->noteSceneCamera(camera);
        }
        g.d.clear();
        std::vector<uint8_t> raw(native.size() * 4);
        std::memcpy(raw.data(), native.data(), raw.size());
        uploadImage(g, 0x2000, 1, 0, 0, 0, 4, 4, raw);
        g.ad({{TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, 0, 2, 2, 1, 0, 0, 0, 0, 0, 0)}});
        sprite(g, 100, 100, 110, 110, mode == 1 ? 127 : 0, 0, 0, 128, 0, (int)mkPrim(6, 0, 1, 0, 1, 1), 0, 2, 4, 4);
        // Real text batches share draw state across black shadows and white
        // foregrounds. A whole-draw black test misses these shadows entirely.
        sprite(g, 120, 100, 130, 110, 127, 127, 127, 128, 0, (int)mkPrim(6, 0, 1, 0, 1, 1), 0, 0, 4, 4);
        sprite(g, 140, 100, 150, 110, 0, 0, 0, 128, 0, (int)mkPrim(6, 0, 1, 0, 1, 1), 0, 0, 4, 1);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            ++g_fail;
            continue;
        }
        const int edge = mode == 0 ? 100 : 200;
        expectPixel(image, 99 * cfg.scale, 104 * cfg.scale, edge, edge, edge, 1,
                    "only inventory font shadow tightens at left edge");
        expectPixel(image, 104 * cfg.scale, 104 * cfg.scale,
                    mode == 0   ? 100
                    : mode == 1 ? 253
                                : 0,
                    mode == 0 ? 100 : 0, mode == 0 ? 100 : 0, 1, "shadow alpha and colored/world/nonfont controls");
        expectPixel(image, 124 * cfg.scale, 104 * cfg.scale, 253, 253, 253, 1,
                    "batched foreground keeps color and opacity");
        expectPixel(image, 144 * cfg.scale, 104 * cfg.scale, 0, 0, 0, 1,
                    "retained prompt pictograms keep native shadow opacity");
    }
}

static void runtimeAtlasTest(Config cfg) {
    for (unsigned factor : {1u, 4u}) {
        cfg.textureUpscale = factor;
        std::vector<uint32_t> native(16, 0x800000ffu), authored(256, 0x8000ff00u);
        const auto hash = textureContentHash(native.data(), 4, 4);
        expectTrue(registerRuntimeTexture(hash, 16, 16, authored.data()), "register authored atlas");
        for (int pass = 0; pass < 3; ++pass) {
            auto gs = Renderer::create(cfg);
            if (!gs) {
                ++g_fail;
                continue;
            }
            Gif g;
            g.ad({{FRAME_1, 1ull << 16},
                  {ZBUF_1, 140ull | (1ull << 32)},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 63ull << 16 | 63ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
            if (pass == 2) {
                // Streaming reuses the same VRAM slot for unrelated images.
                // Make it volatile before putting the selected font back.
                for (unsigned color = 1; color <= 4; ++color) {
                    Gif warm = g;
                    std::vector<uint32_t> pixels(16, 0x80000000u | color);
                    std::vector<uint8_t> raw(pixels.size() * 4);
                    std::memcpy(raw.data(), pixels.data(), raw.size());
                    uploadImage(warm, 0x2000, 1, 0, 0, 0, 4, 4, raw);
                    warm.ad({{TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, 0, 2, 2, 1, 1, 0, 0, 0, 0, 0)}});
                    sprite(warm, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 4, 4);
                    gs->submitGifPacket(GifPath::Path3, warm.d.data(), (uint32_t)warm.d.size());
                    Image scratch;
                    gs->captureFramebuffer(0, 1, 0, 64, 64, scratch);
                }
                expectTrue(gs->stats().texVolatile > 0, "font regression exercised a recycled volatile slot");
            }
            std::vector<uint8_t> bytes(native.size() * 4);
            std::memcpy(bytes.data(), native.data(), bytes.size());
            uploadImage(g, 0x2000, 1, 0, 0, 0, 4, 4, bytes);
            g.ad({{TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, 0, 2, 2, 1, 1, 0, 0, 0, 0, 0)}});
            sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 4, 4);
            gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
            Image image;
            if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
                ++g_fail;
                continue;
            }
            expectPixel(image, 20 * (int)cfg.scale, 20 * (int)cfg.scale, 0, 255, 0, 1,
                        factor == 1 ? "authored atlas first draw with upscale off"
                                    : "authored atlas first draw with async upscale");
        }
    }
}

// Regression (Drakan blob shadows drawn as huge dark polygons / stripes): render targets are allocated with >= 512
// rows, so a 128 wide target created earlier overlaps the 128 wide shadow-map target that was created later at a higher
// base address. A texture whose TBP is exactly the base of the later target has to be sampled from that target, not
// from the older one at an offset (which holds stale memory).
static void waterShoreDepthTest(const Config& cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    constexpr uint32_t shoreZ = 8500000;
    constexpr uint64_t z24 = 140ull | (1ull << 24);
    Gif g;
    g.ad({{FRAME_1, 1ull << 16},
          {ZBUF_1, z24},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 63ull << 16 | 63ull << 48},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1}});
    sprite(g, 0, 0, 64, 64, 120, 30, 10, 128, shoreZ, (int)mkPrim(6, 0, 0, 0, 0, 0));
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());

    SceneGuideCamera phase{};
    phase.sourcePc = 0x161a78u;
    phase.reserved = 1;
    gs->noteSceneCamera(phase);
    g.d.clear();
    g.ad({{ZBUF_1, z24 | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}, {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
    const int blend = (int)mkPrim(6, 0, 0, 0, 1, 0);
    sprite(g, 0, 0, 32, 64, 12, 64, 160, 128, shoreZ + 2304, blend);
    sprite(g, 32, 0, 64, 64, 12, 64, 160, 128, shoreZ + 16384, blend);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    Image image;
    if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
        ++g_fail;
        return;
    }
    expectPixel(image, 16 * cfg.scale, 32 * cfg.scale, 120, 30, 10, 1, "shore wins over nearly coplanar water");
    expectPixel(image, 48 * cfg.scale, 32 * cfg.scale, 12, 64, 160, 1, "water in front of the floor stays visible");
}

static void alphaPipelineTest(Config cfg) {
    waterShoreDepthTest(cfg);
    cfg.textureUpscale = 1;
    for (unsigned mode = 0; mode < 8; ++mode) {
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            return;
        }
        Gif g;
        g.ad({{FRAME_1, 1ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {0x4a, 0},
              {0x49, 0}});
        sprite(g, 0, 0, 64, 64, 0, 0, 200, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        const bool fail = mode == 1 || mode == 2 || mode == 4;
        const bool fba = mode == 0 || mode == 3 || mode == 5;
        g.ad({{ALPHA_1, mkAlpha(0, 1, 0, 1, 0)},
              {0x4a, fba ? 1ull : 0ull},
              {TEST_1, mkTest(fail, 6, 100, mode == 2 ? 3 : 1, 0, 0, 0, 1)}});
        if (mode == 3 || mode == 4)
            g.ad({{FRAME_1, (1ull << 16) | (0x01000000ull << 32)}}); // force SW blend through partial alpha mask
        if (mode == 5)
            g.ad({{0x49, 1}}); // PABE must see source 64, not FBA-forced 192
        if (mode >= 6) {
            std::vector<uint8_t> texels(8, 0);
            if (mode == 6)
                for (unsigned i = 1; i < 8; i += 2)
                    texels[i] = 0x80;
            uploadImage(g, 0x2000, 1, 2, 0, 0, 2, 2, texels);
            g.ad({{TEXA, (128ull << 32) | (1ull << 15) | 128},
                  {TEX1_1, 0},
                  {CLAMP_1, 5},
                  {TEX0_1, mkTex0(0x2000, 1, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0)},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
            sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 1, 1), 0, 0, 2, 2);
        } else
            sprite(g, 0, 0, 64, 64, 100, 0, 0, 64, 0, (int)mkPrim(6, 0, 0, 0, 1, 0));
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
            ++g_fail;
            continue;
        }
        const char* names[] = {"FBA HW source alpha unchanged",        "AFAIL FB_ONLY retains HW blending",
                               "AFAIL RGB_ONLY retains HW blending",   "FBA shader source alpha unchanged",
                               "AFAIL FB_ONLY shader parity",          "FBA does not enable PABE blend",
                               "AEM opaque CT16 black remains opaque", "AEM zero CT16 black remains transparent"};
        const int r = mode == 5 ? 100 : mode >= 6 ? 0 : 50;
        const int b = mode == 5 || mode == 6 ? 0 : mode == 7 ? 200 : 100;
        expectPixel(image, 20 * (int)cfg.scale, 20 * (int)cfg.scale, r, 0, b, 2, names[mode]);
        const unsigned stored = gs->readVram(0, 0, 1, 20, 20) >> 24;
        const unsigned expected = mode == 2 || mode == 6 ? 128 : mode == 7 ? 0 : fba ? 192 : 64;
        expectTrue(stored == expected, "stored framebuffer alpha matches FBA/AFAIL policy");
    }
}

// Diagnostic fixtures for two pending RT sampler defects. Opt-in only until
// validated and corrected: --rt-filter-only. These are NOT game-image proof.
static void rtFilterDiagnostic(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 0;
    for (unsigned mode = 0; mode < 2; ++mode) {
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        Gif g;
        g.ad({{FRAME_1, 0x20ull | (1ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {0x49, 0},
              {0x4a, 0}});
        sprite(g, 0, 0, 64, 64, 0, 0, 0, 0, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        sprite(g, 0, 0, 1, 2, 255, 0, 0, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        g.ad({{FRAME_1, 1ull << 16}});
        sprite(g, 0, 0, 64, 64, 0, 0, 200, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        g.ad({{TEX0_1, mkTex0(0x20u * 32, 1, mode ? 1 : 0, 1, 1, mode ? 1 : 0, 1, 0, 0, 0, 0, 0)},
              {TEX1_1, 0x60},
              {CLAMP_1, mode ? 5ull : 0ull},
              {TEXA, 128ull | (1ull << 15)},
              {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
        const float u = mode ? 1.0f : 0.0f;
        sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, mode ? 1 : 0, 1), u, 0.5f, u, 0.5f);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
            ++g_fail;
            continue;
        }
        expectPixel(image, 20 * (int)cfg.scale, 20 * (int)cfg.scale, mode ? 64 : 128, 0, mode ? 100 : 0, 2,
                    mode ? "CT24 AEM expands each tap before bilinear blend"
                         : "RT repeat wraps each bilinear tap at logical edge");
    }
}

// Native alpha-only masks must follow their inventory RGB page and scissor.
// Depth-only clears and live world draws retain their original coordinates.
static void inventoryAlphaMaskTest(Config cfg) {
    cfg.textureUpscale = 1;
    for (unsigned mode = 0; mode < 5; ++mode) {
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        gs->setHudScaleX(mode == 1 ? 1.0f : .75f);
        gs->setHudSize(1.0f);
        gs->vsync(false); // public live settings take effect at a frame boundary
        const bool depthOnly = mode == 3, world = mode == 2, inverse = mode == 4;
        const uint64_t fullScissor = 511ull << 16 | 511ull << 48;
        Gif init;
        init.ad({{FRAME_1, 8ull << 16},
                 {ZBUF_1, 140ull},
                 {XYOFFSET_1, kOfs},
                 {SCISSOR_1, fullScissor},
                 {PRMODECONT, 1},
                 {COLCLAMP, 1},
                 {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)},
                 {0x49, 0},
                 {0x4a, 0}});
        sprite(init, 0, 0, 512, 512, 0, 0, 200, depthOnly ? 128 : 0, 0x80000000u, (int)mkPrim(6, 0, 0, 0, 0, 0));
        gs->submitGifPacket(GifPath::Path3, init.d.data(), (uint32_t)init.d.size());
        SceneGuideCamera camera{};
        camera.guiScreen = 21;
        gs->noteSceneCamera(camera);
        if (world) {
            SceneGuideCamera phase{};
            phase.sourcePc = 0x139010u;
            gs->noteSceneCamera(phase);
        }
        Gif mask;
        mask.ad({{FRAME_1, (8ull << 16) | ((depthOnly ? 0xffffffffull : 0x00ffffffull) << 32)},
                 {ZBUF_1, 140ull | (depthOnly ? 0ull : 1ull << 32)},
                 {SCISSOR_1, 48ull | (79ull << 16) | (400ull << 32) | (463ull << 48)},
                 {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)}});
        sprite(mask, 32, 400, 96, 464, 255, 255, 255, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        gs->submitGifPacket(GifPath::Path3, mask.d.data(), (uint32_t)mask.d.size());
        if (!depthOnly) {
            // Inventory uses the established left origin: native x=64 maps to 48.
            const unsigned inside = (mode == 1 || world) ? 64 : 48;
            const unsigned outside = (mode == 1 || world) ? 112 : 72;
            expectTrue((gs->readVram(0, 0, 8, inside, 432) >> 24) == 128,
                       "inventory alpha-only mask maps native geometry AND scissor");
            expectTrue((gs->readVram(0, 0, 8, outside, 432) >> 24) == 0,
                       "alpha mask leaves expected exterior untouched");
        } else {
            SceneGuideCamera phase{};
            phase.sourcePc = 0x139010u;
            gs->noteSceneCamera(phase); // test native depth clear using a native world read
        }
        Gif colour;
        colour.ad({{FRAME_1, 8ull << 16},
                   {SCISSOR_1, fullScissor},
                   {ZBUF_1, 140ull | (1ull << 32)},
                   {TEST_1, mkTest(0, 1, 0, 0, !depthOnly, inverse ? 0 : 1, 1, depthOnly ? 2 : 1)}});
        sprite(colour, 0, 384, 128, 480, 200, 0, 0, 128, 0x40000000u, (int)mkPrim(6, 0, 0, 0, 0, 0));
        gs->submitGifPacket(GifPath::Path3, colour.d.data(), (uint32_t)colour.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            ++g_fail;
            continue;
        }
        const int in = (mode == 1 || world || depthOnly) ? 64 : 48;
        const int out = (mode == 1 || world || depthOnly) ? 112 : 72;
        const char* names[] = {"mapped alpha-only DATE mask", "identity page alpha mask",
                               "world ignores inventory metadata", "depth-only clear stays native",
                               "mapped alpha-only inverse DATE mask"};
        expectPixel(image, in * (int)cfg.scale, 432 * (int)cfg.scale, inverse ? 0 : 200, 0, inverse ? 200 : 0, 1,
                    names[mode]);
        expectPixel(image, out * (int)cfg.scale, 432 * (int)cfg.scale, inverse ? 200 : 0, 0, inverse ? 0 : 200, 1,
                    "no mask/RGB transform spill");
        if (mode == 0 || inverse) {
            expectPixel(image, 32 * (int)cfg.scale, 432 * (int)cfg.scale, inverse ? 200 : 0, 0, inverse ? 0 : 200, 1,
                        "mapped left scissor clips mask geometry");
            expectPixel(image, 64 * (int)cfg.scale, 432 * (int)cfg.scale, inverse ? 200 : 0, 0, inverse ? 0 : 200, 1,
                        "mapped right scissor clips mask geometry");
        }
    }
}

// Equipment health fill: a 128x128 texture starts on the right-hand page of
// a 128-wide RT. GS pages carry into the next row; a linear SRV offset cannot.
static void rtShiftedRowTest(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 1;
    for (unsigned mode = 0; mode < 3; ++mode) {
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        const uint32_t parent = 0x100;
        const uint32_t tbp = parent * 32 + (mode == 0 ? 9 : mode == 1 ? 8 : 0) * 32;
        Gif g;
        g.ad({{FRAME_1, parent | (2ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 127ull << 16 | 511ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {0x49, 0},
              {0x4a, 0}});
        sprite(g, 0, 0, 128, 128, 40, 40, 40, 140, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        std::vector<uint8_t> atlas(128 * 128 * 4);
        for (unsigned y = 0; y < 128; ++y)
            for (unsigned x = 0; x < 128; ++x) {
                const float dx = (float)x + .5f - 58.5f, dy = (float)y + .5f - 97.5f;
                const size_t p = ((size_t)y * 128 + x) * 4;
                atlas[p] = atlas[p + 1] = atlas[p + 2] = 128;
                atlas[p + 3] = dx * dx + dy * dy < 30 * 30 ? 128 : 0;
            }
        uploadImage(g, tbp, 2, 0, 0, 0, 128, 128, atlas);
        g.ad({{FRAME_1, 8ull << 16}, {SCISSOR_1, 511ull << 16 | 511ull << 48}});
        sprite(g, 0, 0, 512, 512, 0, 0, 200, 0, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        g.ad({{TEX0_1, mkTex0(tbp, 2, 0, mode == 2 ? 8 : 7, 7, 1, 0, 0, 0, 0, 0, 0)},
              {TEX1_1, 0},
              {CLAMP_1, 5},
              {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)},
              {TEST_1, mkTest(1, 6, 2, 0, 0, 0, 1, 1)}});
        sprite(g, 14, 433, 74, 493, 72, 0, 0, 128, 0x7fffffffu, (int)mkPrim(6, 0, 1, 0, 1, 1), 28.5f, 127.5f, 88.5f,
               67.5f);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            ++g_fail;
            continue;
        }
        const char* names[] = {"shifted-row orb uses GS page addressing", "aligned-row RT subview remains valid",
                               "zero-origin larger logical texture keeps RT path"};
        expectPixel(image, 44 * (int)cfg.scale, 463 * (int)cfg.scale, 72, 0, 0, 1, names[mode]);
        expectPixel(image, 68 * (int)cfg.scale, 438 * (int)cfg.scale, 0, 0, 200, 1,
                    "orb top-right exterior is transparent, not stretched red");
        expectPixel(image, 20 * (int)cfg.scale, 438 * (int)cfg.scale, 0, 0, 200, 1,
                    "orb top-left exterior stays transparent");
        expectTrue((gs->readVram(0, 0, 8, 68, 438) >> 24) == 0, "orb exterior stored alpha stays zero");
        // The atlas is an uploaded image in all three placements: never sampled from the target's native
        // resolution mirror of it (issue 6; modes 1 and 2 used the target before).
        expectTrue(gs->stats().rtSamples == 0, "uploaded atlas decodes VRAM wherever it starts in the target");
    }
}

// Regression (first inventory open showed native art for a while): the HD pack image of a GUI page texture is on
// screen on its first draw even when the worker pool is busy with background upscales of world textures.
static void guiPagePackFirstFrameTest(Config cfg, const std::string& outDir) {
    cfg.textureUpscale = 8;
    cfg.textureUpscaleSync = false;
    cfg.textureReplace = true;
    cfg.textureDir = outDir + "/gui-page-pack";
    std::filesystem::create_directories(cfg.textureDir);
    std::vector<uint32_t> native(16, 0x800000ddu);
    const auto hash = textureContentHash(native.data(), 4, 4);
    char name[32];
    std::snprintf(name, sizeof(name), "/%016llx.png", (unsigned long long)hash);
    Image replacement;
    replacement.width = replacement.height = 16;
    replacement.rgba.resize(16 * 16 * 4);
    for (size_t i = 0; i < replacement.rgba.size(); i += 4) {
        replacement.rgba[i + 1] = 255;
        replacement.rgba[i + 3] = 255;
    }
    expectTrue(writePng((cfg.textureDir + name).c_str(), replacement), "write GUI page pack fixture");
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    const int textured = (int)mkPrim(6, 0, 1, 0, 0, 1);
    Gif g;
    g.ad({{FRAME_1, 1ull << 16},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 63ull << 16 | 63ull << 48},
          {PRMODECONT, 1},
          {COLCLAMP, 1},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
    // Gameplay: a burst of new world textures (smooth art, distinct per texture) fills the pool with 8x upscales.
    for (uint32_t k = 0; k < 48; ++k) {
        std::vector<uint8_t> raw(64 * 64 * 4);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                uint8_t* p = &raw[(y * 64 + x) * 4];
                p[0] = (uint8_t)(x * 3 + k);
                p[1] = (uint8_t)(y * 3 + ((x / 8 + y / 8) % 2) * 20);
                p[2] = (uint8_t)(k * 5);
                p[3] = 0x80;
            }
        const uint32_t tbp = 0x2400 + k * 0x20;
        uploadImage(g, tbp, 1, 0, 0, 0, 64, 64, raw);
        g.ad({{TEXFLUSH, 0}, {TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(tbp, 1, 0, 6, 6, 1, 1, 0, 0, 0, 0, 0)}});
        sprite(g, 0, 0, 32, 32, 128, 128, 128, 128, 0, textured, 0, 0, 64, 64);
    }
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    g.d.clear();
    expectTrue(gs->stats().texUpPending > 4, "world upscales are still queued");
    // The inventory opens: its page texture (exact pack image) is drawn for the first time.
    SceneGuideCamera camera{};
    camera.guiScreen = 21;
    gs->noteSceneCamera(camera);
    std::vector<uint8_t> raw(native.size() * 4);
    std::memcpy(raw.data(), native.data(), raw.size());
    uploadImage(g, 0x2000, 1, 0, 0, 0, 4, 4, raw);
    g.ad({{TEXFLUSH, 0}, {TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, 0, 2, 2, 1, 1, 0, 0, 0, 0, 0)}});
    sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, textured, 0, 0, 4, 4);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    Image image;
    expectTrue(gs->captureFramebuffer(0, 1, 0, 64, 64, image), "capture GUI page");
    expectPixel(image, 40 * cfg.scale, 40 * cfg.scale, 0, 255, 0, 1,
                "GUI page pack image on its first draw despite queued world upscales");
}

// A menu page's picture is remembered and built on the workers after the next start: opening the page then shows the
// same sharp picture without building anything, also long after the picture was made.
static void menuPictureTest(Config cfg, const std::string& outDir) {
    std::printf("menu pictures built ahead\n");
    cfg.textureUpscale = 4;
    cfg.textureUpscaleSync = false;
    cfg.textureReplace = false;
    cfg.menuPictureFile = outDir + "/menu-pictures-test.bin";
    std::remove(cfg.menuPictureFile.c_str());
    std::vector<uint8_t> raw(64 * 64 * 4);
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            uint8_t* p = &raw[(y * 64 + x) * 4];
            p[0] = (uint8_t)(x * 4);
            p[1] = (uint8_t)(y * 4);
            p[2] = (uint8_t)((x / 4 + y / 4) % 2 * 200);
            p[3] = 0x80;
        }
    Image shown[3];
    uint64_t before[3]{}, after[3]{};
    for (int start = 0; start < 3; ++start) {
        if (start == 2) { // a cut off file must not hurt: the picture is made in the draw and remembered again
            std::error_code ec;
            std::filesystem::resize_file(cfg.menuPictureFile, 1000, ec);
            expectTrue(!ec, "cut the remembered pictures off");
        }
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            return;
        }
        for (int i = 0; i < 400; ++i) { // the title screen; more frames than an unused picture is kept
            gs->vsync(true);
            if (i < 100)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        before[start] = gs->stats().texUpscaled;
        SceneGuideCamera camera{};
        camera.guiScreen = 21;
        gs->noteSceneCamera(camera);
        Gif g;
        g.ad({{FRAME_1, 1ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        uploadImage(g, 0x2000, 1, 0, 0, 0, 64, 64, raw);
        g.ad({{TEXFLUSH, 0}, {TEX1_1, 0}, {CLAMP_1, 5}, {TEX0_1, mkTex0(0x2000, 1, 0, 6, 6, 1, 1, 0, 0, 0, 0, 0)}});
        sprite(g, 0, 0, 64, 64, 128, 128, 128, 128, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 64, 64);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        expectTrue(gs->captureFramebuffer(0, 1, 0, 64, 64, shown[start]), "capture the menu page");
        gs->vsync(true);
        after[start] = gs->stats().texUpscaled;                     // published at the end of the frame
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the picture is written by a worker
    }
    expectTrue(before[0] == 0 && after[0] == 1, "first start: the picture is made when the page opens");
    expectTrue(before[1] == 1 && after[1] == 1, "second start: the picture is ready before the page opens");
    expectTrue(before[2] == 0 && after[2] == 1, "damaged file: the picture is made when the page opens");
    expectTrue(shown[0].rgba == shown[1].rgba && shown[0].rgba == shown[2].rgba, "the page looks the same each time");
    std::remove(cfg.menuPictureFile.c_str());
}

static void aliasedPackTest(Config cfg, const std::string& outDir) {
    cfg.textureUpscale = 1;
    cfg.textureUpscaleSync = true;
    cfg.textureReplace = true;
    cfg.textureFilter = 1;
    cfg.textureDir = outDir + "/aliased-pack";
    std::filesystem::create_directories(cfg.textureDir);
    std::vector<uint32_t> native(128 * 128);
    for (unsigned y = 8; y < 12; ++y)
        for (unsigned x = 8; x < 12; ++x)
            native[y * 128 + x] = 0x80c80000u;
    std::vector<uint8_t> raw(native.size() * 4);
    std::memcpy(raw.data(), native.data(), raw.size());
    const auto hash = textureContentHash(native.data(), 128, 128);
    char name[32];
    std::snprintf(name, sizeof(name), "/%016llx.png", (unsigned long long)hash);
    Image replacement;
    replacement.width = replacement.height = 256;
    replacement.rgba.resize(256 * 256 * 4);
    // The static pack art leaves the fill area transparent.
    for (unsigned y = 16; y < 24; ++y)
        for (unsigned x = 16; x < 24; ++x) {
            const size_t pixel = (y * 256 + x) * 4;
            replacement.rgba[pixel + 1] = 255;
            replacement.rgba[pixel + 3] = 255;
        }
    expectTrue(writePng((cfg.textureDir + name).c_str(), replacement), "write aliased atlas pack fixture");
    // The same capture can be present in an existing pack, even though the current texture was drawn.
    auto drawn = native;
    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < (y < 32 ? 128u : 64u); ++x)
            drawn[y * 128 + x] = 0x800000c8u;
    const auto drawnHash = textureContentHash(drawn.data(), 128, 128);
    std::snprintf(name, sizeof(name), "/%016llx.png", (unsigned long long)drawnHash);
    expectTrue(writePng((cfg.textureDir + name).c_str(), replacement), "write stale replacement for the drawn atlas");
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }

    constexpr uint32_t parent = 0x100;
    constexpr uint32_t atlas = (parent + 9) * 32;
    const int plain = (int)mkPrim(6, 0, 0, 0, 0, 0);
    const int textured = (int)mkPrim(6, 0, 1, 0, 0, 1);
    Gif g;
    g.ad({{FRAME_1, 1ull << 16},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 63ull << 16 | 63ull << 48},
          {PRMODECONT, 1},
          {COLCLAMP, 1},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
    uploadImage(g, atlas, 2, 0, 0, 0, 128, 128, raw);
    g.ad({{TEX0_1, mkTex0(atlas, 2, 0, 7, 7, 1, 1, 0, 0, 0, 0, 0)}, {TEX1_1, 0}, {CLAMP_1, 5}});
    sprite(g, 0, 0, 16, 16, 128, 128, 128, 128, 0, textured, 8, 8, 24, 24);
    g.ad({{FRAME_1, parent | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 511ull << 48}});
    sprite(g, 0, 128, 128, 192, 200, 0, 0, 128, 0, plain); // producer covers the atlas's first page
    g.ad({{FRAME_1, 1ull << 16}, {SCISSOR_1, 63ull << 16 | 63ull << 48}, {TEXFLUSH, 0}});
    sprite(g, 16, 0, 32, 16, 128, 128, 128, 128, 0, textured, 8, 8, 24, 24);
    uploadImage(g, atlas, 2, 0, 0, 0, 128, 128, raw);
    g.ad({{TEXFLUSH, 0}});
    sprite(g, 32, 0, 48, 16, 128, 128, 128, 128, 0, textured, 8, 8, 24, 24);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    Image image;
    if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
        ++g_fail;
        return;
    }
    expectPixel(image, 2 * cfg.scale, 2 * cfg.scale, 0, 255, 0, 1, "static atlas can use its pack image");
    expectPixel(image, 8 * cfg.scale, 8 * cfg.scale, 0, 0, 0, 1, "static atlas fill is transparent");
    expectPixel(image, 24 * cfg.scale, 8 * cfg.scale, 200, 0, 0, 1, "GPU-written fill survives the static pack match");
    expectPixel(image, 34 * cfg.scale, 2 * cfg.scale, 0, 255, 0, 1, "host reupload restores the pack image");

    Gif redraw;
    redraw.ad({{FRAME_1, parent | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 511ull << 48}});
    sprite(redraw, 0, 128, 128, 192, 200, 0, 0, 128, 0, plain);
    gs->submitGifPacket(GifPath::Path3, redraw.d.data(), (uint32_t)redraw.d.size());
    expectTrue(gs->readVram(0, atlas, 2, 8, 8) == 0x800000c8u, "readback has the live fill in GS memory");
    Gif fromMemory;
    fromMemory.ad({{FRAME_1, 1ull << 16}, {SCISSOR_1, 63ull << 16 | 63ull << 48}, {TEXFLUSH, 0}});
    sprite(fromMemory, 0, 16, 16, 32, 128, 128, 128, 128, 0, textured, 8, 8, 24, 24);
    std::memcpy(raw.data(), drawn.data(), raw.size());
    uploadImage(fromMemory, atlas, 2, 0, 0, 0, 128, 128, raw);
    fromMemory.ad({{TEXFLUSH, 0}});
    sprite(fromMemory, 16, 16, 32, 32, 128, 128, 128, 128, 0, textured, 8, 8, 24, 24);
    gs->submitGifPacket(GifPath::Path3, fromMemory.d.data(), (uint32_t)fromMemory.d.size());
    if (!gs->captureFramebuffer(0, 1, 0, 64, 64, image)) {
        ++g_fail;
        return;
    }
    expectPixel(image, 8 * cfg.scale, 24 * cfg.scale, 200, 0, 0, 1,
                "readback preserves the live fill despite a pack match");
    expectPixel(image, 18 * cfg.scale, 18 * cfg.scale, 0, 255, 0, 1, "identical host upload can use pack art again");
}

// Regression: a rejected shifted-row alias is decoded and cached, then
// overlapping GPU writes occur without any RAM write-clock change. TEXFLUSH
// must make the next sample observe those writes. No capture/readVram/vsync
// may intervene between the two samples: a readback would mask the defect.
// The checkedClock-only cache guard failed this fixture; not game-image proof.
static void rtCacheCoherenceDiagnostic(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 1;
    cfg.smoothMenuHighlight = false;
    for (unsigned mode = 0; mode < 3; ++mode) {
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        const uint32_t parent = 0x100, tbp = parent * 32 + 9 * 32;
        const uint64_t dst = 8ull << 16, src = parent | (2ull << 16);
        const uint64_t fullScissor = 511ull << 16 | 511ull << 48;
        const int plain = (int)mkPrim(6, 0, 0, 0, 0, 0);
        const int textured = (int)mkPrim(6, 0, 1, 0, 0, 1);
        const bool nonoverlap = mode == 2;
        Gif g;
        g.ad({{FRAME_1, dst},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, fullScissor},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {0x49, 0},
              {0x4a, 0}});
        sprite(g, 0, 0, 128, 64, 0, 0, 0, 128, 0, plain);
        g.ad({{FRAME_1, src}, {SCISSOR_1, 127ull << 16 | 511ull << 48}});
        sprite(g, 0, 0, 128, 512, 200, 0, 0, 128, 0, plain);
        auto sample = [&](float x) {
            g.ad({{FRAME_1, dst},
                  {SCISSOR_1, fullScissor},
                  {TEXFLUSH, 0},
                  {TEX0_1, mkTex0(tbp, 2, 0, 7, 7, 1, 1, 0, 0, 0, 0, 0)},
                  {TEX1_1, 0},
                  {CLAMP_1, 5}});
            // Exercise both the right page and the page carrying into row160.
            sprite(g, x, 8, x + 16, 24, 128, 128, 128, 128, 0, textured, 0, 0, 16, 16);
            sprite(g, x, 32, x + 16, 48, 128, 128, 128, 128, 0, textured, 64, 0, 80, 16);
        };
        sample(8); // first resolve flushes the source and warms the decoded cache
        g.ad({{FRAME_1, src}, {SCISSOR_1, 127ull << 16 | 511ull << 48}});
        sprite(g, 0, nonoverlap ? 384 : 128, 128, nonoverlap ? 416 : 288, 0, 0, 200, 128, 0, plain);
        if (mode == 1) {
            // An unrelated host upload advances only the RAM clock. It must
            // not be necessary for overlapping GPU writes to become visible.
            uploadImage(g, 0x3f00, 1, 0, 0, 0, 1, 1, std::vector<uint8_t>{0, 0, 0, 128});
        }
        sample(40);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 128, 64, image)) {
            ++g_fail;
            continue;
        }
        std::printf("shifted alias cache coherence: %s (scale %u)\n",
                    mode == 0   ? "overlapping GPU write, no RAM upload"
                    : mode == 1 ? "unrelated RAM-clock control"
                                : "nonoverlapping GPU-write control",
                    cfg.scale);
        const int scale = (int)cfg.scale;
        expectPixel(image, 16 * scale, 16 * scale, 200, 0, 0, 1, "first sample warms cache from red GPU data");
        expectPixel(image, 16 * scale, 40 * scale, 200, 0, 0, 1, "first sample follows GS page-row carry");
        expectPixel(image, 48 * scale, 16 * scale, nonoverlap ? 200 : 0, 0, nonoverlap ? 0 : 200, 1,
                    "cached sample observes overlapping GPU write");
        expectPixel(image, 48 * scale, 40 * scale, nonoverlap ? 200 : 0, 0, nonoverlap ? 0 : 200, 1,
                    "cached carried page observes GPU write");
        expectTrue(gs->stats().rtSamples == 0, "both shifted alias samples use decoded fallback");
        // The texture aliases a dirty target, so it is assembled from the target's GPU copy (no readback) and
        // rebuilt after any later write into that target, including the nonoverlapping control.
        expectTrue(gs->stats().aliasedTextures == 2u, "aliased texture assembled on the GPU, rebuilt after the write");
        expectTrue(gs->stats().textureDecodes == 2u, "rebuild after a write into the aliased target");
    }
}

// Per-frame uploads must not force GPU readbacks or redundant texture rebuilds:
// (a) re-uploading identical texture bytes keeps the decoded texture; changed bytes decode again;
// (b) an image upload into a freshly drawn frame buffer is applied to the GPU target, keeping the rest of it;
// (c) a CLUT load reads back only the CLUT's own blocks, not a dirty target that follows it in memory.
static void uploadCoherenceTest(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 1;
    cfg.smoothMenuHighlight = false;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    const int plain = (int)mkPrim(6, 0, 0, 0, 0, 0), textured = (int)mkPrim(6, 0, 1, 0, 0, 1);
    const uint64_t fullScissor = 511ull << 16 | 511ull << 48;
    auto solid = [](uint32_t w, uint32_t h, uint8_t r, uint8_t gg, uint8_t b) {
        std::vector<uint8_t> v((size_t)w * h * 4);
        for (size_t i = 0; i < v.size(); i += 4) {
            v[i] = r;
            v[i + 1] = gg;
            v[i + 2] = b;
            v[i + 3] = 128;
        }
        return v;
    };
    Gif g;
    g.ad({{FRAME_1, 8ull << 16},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, fullScissor},
          {PRMODECONT, 1},
          {COLCLAMP, 1},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {0x49, 0},
          {0x4a, 0}});
    sprite(g, 0, 0, 512, 512, 200, 0, 0, 128, 0, plain);
    // (b) 16x16 patch into the drawn frame buffer, then a later draw elsewhere.
    uploadImage(g, 0, 8, 0, 0, 0, 16, 16, solid(16, 16, 0, 200, 0));
    sprite(g, 100, 100, 120, 120, 0, 0, 200, 128, 0, plain);
    // (a) the same texture bytes uploaded twice, then different bytes.
    const uint32_t tbp = 0x2800;
    const auto texDraw = [&](float x) {
        g.ad({{TEXFLUSH, 0}, {TEX0_1, mkTex0(tbp, 1, 0, 4, 4, 1, 1, 0, 0, 0, 0, 0)}, {TEX1_1, 0}, {CLAMP_1, 5}});
        sprite(g, x, 200, x + 16, 216, 128, 128, 128, 128, 0, textured, 0, 0, 16, 16);
    };
    uploadImage(g, tbp, 1, 0, 0, 0, 16, 16, solid(16, 16, 200, 200, 0));
    texDraw(200);
    uploadImage(g, tbp, 1, 0, 0, 0, 16, 16, solid(16, 16, 200, 200, 0));
    texDraw(232);
    uploadImage(g, tbp, 1, 0, 0, 0, 16, 16, solid(16, 16, 0, 200, 200));
    texDraw(264);
    // (c) a dirty target at page 0x100 and a 256-entry CT32 CLUT in the four blocks just before it.
    const uint32_t parent = 0x100, cbp = parent * 32 - 4, t8 = 0x3000;
    g.ad({{FRAME_1, parent | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 127ull << 48}});
    sprite(g, 0, 0, 128, 128, 40, 40, 40, 128, 0, plain);
    uploadImage(g, cbp, 1, 0, 0, 0, 16, 16, solid(16, 16, 200, 0, 200));
    uploadImage(g, t8, 2, 0x13, 0, 0, 16, 16, std::vector<uint8_t>(16 * 16, 1));
    g.ad({{FRAME_1, 8ull << 16},
          {SCISSOR_1, fullScissor},
          {TEXFLUSH, 0},
          {TEX0_1, mkTex0(t8, 2, 0x13, 4, 4, 1, 1, cbp, 0, 0, 0, 1)},
          {TEX1_1, 0},
          {CLAMP_1, 5}});
    sprite(g, 300, 300, 316, 316, 128, 128, 128, 128, 0, textured, 0, 0, 16, 16);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    const auto& st = gs->stats();
    std::printf("  upload coherence: decodes %llu revalidated %llu target uploads %llu readbacks %llu\n",
                (unsigned long long)st.textureDecodes, (unsigned long long)st.textureRevalidated,
                (unsigned long long)st.targetUploads, (unsigned long long)st.rtReadbacks);
    expectTrue(st.rtReadbacks == 0, "frame-buffer patch and CLUT load cause no target readback");
    expectTrue(st.targetUploads >= 1, "frame-buffer patch applied to the GPU target");
    expectTrue(st.textureRevalidated == 1, "identical re-upload keeps the decoded texture");
    Image image;
    if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
        ++g_fail;
        return;
    }
    const int s = (int)cfg.scale;
    expectPixel(image, 8 * s, 8 * s, 0, 200, 0, 1, "uploaded patch visible in the frame buffer");
    expectPixel(image, 40 * s, 8 * s, 200, 0, 0, 1, "frame buffer around the patch keeps the GPU drawing");
    expectPixel(image, 110 * s, 110 * s, 0, 0, 200, 1, "later draw over the target after the patch");
    expectPixel(image, 208 * s, 208 * s, 200, 200, 0, 1, "first texture upload");
    expectPixel(image, 240 * s, 208 * s, 200, 200, 0, 1, "identical re-upload samples the same texture");
    expectPixel(image, 272 * s, 208 * s, 0, 200, 200, 1, "changed texture bytes are visible");
    expectPixel(image, 308 * s, 308 * s, 200, 0, 200, 1, "CLUT next to a dirty target is read correctly");
}

// The game streams a CLUT and its image through VRAM every frame, over blocks a scratch target occupies. An upload that
// is applied to the target makes those blocks identical on the GPU and in memory, so reading exactly them (a CLUT load)
// must not read the whole target back, and the target must keep both the upload and the GPU drawing around it.
static void uploadReadSkipTest(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 1;
    cfg.smoothMenuHighlight = false;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    const int plain = (int)mkPrim(6, 0, 0, 0, 0, 0), textured = (int)mkPrim(6, 0, 1, 0, 0, 1);
    const uint64_t fullScissor = 511ull << 16 | 511ull << 48;
    auto solid = [](uint32_t w, uint32_t h, uint8_t r, uint8_t gg, uint8_t b) {
        std::vector<uint8_t> v((size_t)w * h * 4);
        for (size_t i = 0; i < v.size(); i += 4) {
            v[i] = r;
            v[i + 1] = gg;
            v[i + 2] = b;
            v[i + 3] = 128;
        }
        return v;
    };
    Gif g;
    g.ad({{FRAME_1, 8ull << 16},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, fullScissor},
          {PRMODECONT, 1},
          {COLCLAMP, 1},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {0x49, 0},
          {0x4a, 0}});
    sprite(g, 0, 0, 512, 512, 200, 0, 0, 128, 0, plain);
    // A 128x128 CT32 target at page 0x100 drawn on the GPU (dirty), then a CLUT image uploaded over its first four
    // blocks.
    const uint32_t parent = 0x100, cbp = parent * 32, t8 = 0x3000;
    g.ad({{FRAME_1, parent | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 127ull << 48}});
    sprite(g, 0, 0, 128, 128, 40, 40, 40, 128, 0, plain);
    uploadImage(g, cbp, 1, 0, 0, 0, 16, 16, solid(16, 16, 200, 0, 200));
    uploadImage(g, t8, 2, 0x13, 0, 0, 16, 16, std::vector<uint8_t>(16 * 16, 1));
    g.ad({{FRAME_1, 8ull << 16},
          {SCISSOR_1, fullScissor},
          {TEXFLUSH, 0},
          {TEX0_1, mkTex0(t8, 2, 0x13, 4, 4, 1, 1, cbp, 0, 0, 0, 1)},
          {TEX1_1, 0},
          {CLAMP_1, 5}});
    sprite(g, 300, 300, 316, 316, 128, 128, 128, 128, 0, textured, 0, 0, 16, 16);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    const auto& st = gs->stats();
    std::printf("  upload read skip: target uploads %llu readbacks %llu skipped %llu\n",
                (unsigned long long)st.targetUploads, (unsigned long long)st.rtReadbacks,
                (unsigned long long)st.rtReadbacksSkipped);
    expectTrue(st.targetUploads >= 1, "CLUT image applied to the dirty target");
    expectTrue(st.rtReadbacks == 0, "CLUT load over just-uploaded blocks of a dirty target needs no readback");
    expectTrue(st.rtReadbacksSkipped >= 1, "the skipped readback is counted");
    Image image;
    if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
        ++g_fail;
        return;
    }
    const int s = (int)cfg.scale;
    expectPixel(image, 308 * s, 308 * s, 200, 0, 200, 1, "CLUT entry comes from the uploaded blocks");
    Image target;
    if (!gs->captureFramebuffer(parent, 2, 0, 128, 128, target)) {
        ++g_fail;
        return;
    }
    expectPixel(target, 4 * s, 4 * s, 200, 0, 200, 1, "target holds the uploaded blocks");
    expectPixel(target, 60 * s, 60 * s, 40, 40, 40, 1, "target keeps the GPU drawing around the upload");
    // Everything the GPU still owns must reach memory when something later reads other blocks of the target.
    gs->flushToMemory();
    expectTrue(gs->stats().rtReadbacks >= 1, "a later full flush reads the target back");
}

// Verify exact CPU-known sprite output against actual GPU pixels and exercise conservative fallbacks.
static void solidMirrorTest(Config cfg) {
    GsDrawState state{};
    state.flags = DF_SPRITE | DF_ABE;
    state.alpha = 0xa;
    state.zbuf = 1ull << 32;
    state.scissor = 63ull << 16 | 63ull << 48;
    DrawVertex vertices[6]{};
    const float xy[6][2]{{0, 0}, {4, 0}, {0, 4}, {4, 0}, {4, 4}, {0, 4}};
    for (unsigned i = 0; i < 6; ++i) {
        vertices[i].x = xy[i][0];
        vertices[i].y = xy[i][1];
        vertices[i].r = vertices[i].g = vertices[i].b = 127;
        vertices[i].a = 128;
    }
    expectTrue(bool(solidMirror(state, vertices, 6, false, 64, 64)), "constant blend sprite is provably CPU-known");
    expectTrue(!solidMirror(state, vertices, 6, true, 64, 64), "real textures require the GPU result");
    std::vector<DrawVertex> batch(vertices, vertices + 6);
    batch.insert(batch.end(), vertices, vertices + 6);
    expectTrue(solidMirrors(state, batch.data(), 12, false, 64, 64).size() == 2,
               "bounded sprite batches retain submission order");
    batch.back().r = 1;
    expectTrue(solidMirrors(state, batch.data(), 12, false, 64, 64).empty(),
               "one uncertain sprite rejects the entire CPU mirror batch");
    expectTrue(solidMirrors(state, vertices, 6 * 65, false, 64, 64).empty(),
               "oversized batches are rejected before reading vertex data");
    for (unsigned rejection = 0; rejection < 9; ++rejection) {
        auto changed = state;
        auto verts = std::vector<DrawVertex>(vertices, vertices + 6);
        switch (rejection) {
            case 0:
                changed.test = 1ull << 14;
                break; // destination alpha
            case 1:
                changed.test = 1ull << 16 | 2ull << 17;
                break; // depth dependency
            case 2:
                changed.test = 1 | 2ull << 1;
                break; // alpha rejection
            case 3:
                changed.alpha = 0x44;
                break; // destination blend
            case 4:
                changed.frame = 1ull << 32;
                break; // partial bit mask
            case 5:
                changed.flags |= DF_FGE;
                break;
            case 6:
                verts[4].x = 3;
                break; // not the expected rectangle
            case 7:
                verts[2].r = 0;
                break; // interpolated color
            case 8:
                verts[0].x = 0.5f;
                break; // fractional coverage
        }
        expectTrue(!solidMirror(changed, verts.data(), 6, false, 64, 64), "uncertain sprite retains GPU readback");
    }
    for (uint32_t scale : {1u, 4u}) {
        cfg.scale = scale;
        cfg.textureUpscale = 1;
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        constexpr uint32_t parent = 0x100, base = parent * 32;
        Gif g;
        uploadImage(g, base, 1, 0, 0, 0, 64, 64, std::vector<uint8_t>(64 * 64 * 4, 17));
        g.ad({{FRAME_1, parent | 1ull << 16},
              {ZBUF_1, 140ull | 1ull << 32},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(1, 1, 0, 0, 0, 0, 1, 1)},
              {ALPHA_1, 0xa},
              {0x49, 0},
              {0x4a, 0},
              {TEX0_1, mkTex0(0x2000, 8, PSM_Z32, 10, 10, 1, 1, 0, 0, 0, 0, 0)}});
        sprite(g, 0, 0, 4, 4, 127, 127, 127, 128, 0, int(mkPrim(6, 0, 1, 0, 1, 0)));
        sprite(g, 8, 0, 12, 4, 88, 22, 33, 7, 0, int(mkPrim(6, 0, 1, 0, 1, 0)));
        sprite(g, 10, 2, 14, 6, 55, 66, 77, 129, 0, int(mkPrim(6, 0, 1, 0, 1, 0)));
        g.ad({{SCISSOR_1, 4ull | 6ull << 16 | 3ull << 32 | 5ull << 48}, {0x4a, 1}});
        sprite(g, 2, 1, 8, 8, 23, 45, 67, 5, 0, int(mkPrim(6, 0, 0, 0, 1, 0)));
        gs->submitGifPacket(GifPath::Path3, g.d.data(), uint32_t(g.d.size()));
        Image image;
        const bool captured = gs->captureFramebuffer(parent, 1, 0, 64, 64, image);
        gs->flushToMemory();
        expectTrue(gs->stats().rtReadbacks == 0, "solid sprites reach CPU memory without a GPU readback");
        // A rejected GPU draw changes no pixels but invalidates the mirror
        // proof. Force a real readback so alpha is checked against the GPU,
        // not only against the CPU value the optimization wrote itself.
        Gif invalidate;
        invalidate.ad({{SCISSOR_1, 63ull << 16 | 63ull << 48}, {TEST_1, mkTest(1, 0, 0, 0, 0, 0, 1, 1)}});
        sprite(invalidate, 0, 0, 64, 64, 0, 0, 0, 0, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, invalidate.d.data(), uint32_t(invalidate.d.size()));
        gs->flushToMemory();
        expectTrue(gs->stats().rtReadbacks == 1, "GPU oracle performs an actual readback including alpha");
        bool exact = captured;
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                uint32_t expected = 0x11111111;
                if (x < 4 && y < 4)
                    expected = 0x807f7f7f;
                if (x >= 8 && x < 12 && y < 4)
                    expected = 0x07211658;
                if (x >= 10 && x < 14 && y >= 2 && y < 6)
                    expected = 0x814d4237;
                if (x >= 4 && x <= 6 && y >= 3 && y <= 5)
                    expected = 0x85432d17;
                exact &= gs->readVram(PSM_CT32, base, 1, x, y) == expected;
                if (captured) {
                    const size_t at = (size_t(y * scale + scale / 2) * image.width + x * scale + scale / 2) * 4;
                    exact &= image.rgba[at] == (expected & 255) && image.rgba[at + 1] == ((expected >> 8) & 255) &&
                             image.rgba[at + 2] == ((expected >> 16) & 255);
                }
            }
        expectTrue(exact, "solid mirror matches GPU RGB and raw VRAM alpha, scissor, FBA and untouched pixels");
        Gif dirty;
        dirty.ad({{SCISSOR_1, 63ull << 16 | 127ull << 48}, {0x4a, 0}, {TEST_1, mkTest(1, 1, 0, 0, 0, 0, 1, 1)}});
        sprite(dirty, 0, 0, 64, 128, 5, 6, 7, 128, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
        sprite(dirty, 0, 0, 4, 4, 9, 10, 11, 128, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, dirty.d.data(), uint32_t(dirty.d.size()));
        gs->flushToMemory();
        expectTrue(gs->stats().rtReadbacks == 2 && gs->readVram(PSM_CT32, base, 1, 40, 40) == 0x80070605 &&
                       gs->readVram(PSM_CT32, base, 1, 0, 0) == 0x800b0a09,
                   "existing GPU-only pixels force the normal readback fallback");
        Gif wrapping;
        wrapping.ad({{FRAME_1, 0x1ffull | 1ull << 16}, {SCISSOR_1, 63ull << 16 | 63ull << 48}});
        sprite(wrapping, 0, 0, 4, 4, 12, 13, 14, 128, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, wrapping.d.data(), uint32_t(wrapping.d.size()));
        gs->flushToMemory();
        // The target object on the last page is taller than memory, but this sprite lies in its first page row,
        // which exists: mirrored (the game's per-frame 4 x 4 probe, see lastPageMirrorTest). A sprite that reaches
        // the rows past the end of memory keeps the readback.
        expectTrue(gs->stats().rtReadbacks == 2 && gs->readVram(PSM_CT32, 0x1ffu * 32u, 1, 1, 1) == 0x800e0d0c,
                   "sprite inside the last page of a target crossing the VRAM boundary is mirrored");
        Gif past;
        past.ad({{FRAME_1, 0x1ffull | 1ull << 16}, {SCISSOR_1, 63ull << 16 | 63ull << 48}});
        sprite(past, 0, 0, 4, 40, 15, 16, 17, 128, 0, int(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, past.d.data(), uint32_t(past.d.size()));
        gs->flushToMemory();
        expectTrue(gs->stats().rtReadbacks == 3, "sprite reaching rows past the VRAM boundary retains GPU readback");
    }
}

static void partialUploadTest(Config cfg) {
    cfg.textureUpscale = 1;
    const uint32_t parent = 0x100, base = parent * 32;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    for (const uint32_t format : {gsr::PSM_CT32, gsr::PSM_CT24, gsr::PSM_CT16, gsr::PSM_T8, gsr::PSM_T4, gsr::PSM_T8H,
                                  gsr::PSM_T4HL, gsr::PSM_T4HH})
        for (const bool abandon : {false, true}) {
            const uint64_t readbacksBefore = gs->stats().rtReadbacks;
            Gif g;
            g.ad({{FRAME_1, parent | (2ull << 16)},
                  {ZBUF_1, 140ull | (1ull << 32)},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 127ull << 16 | 127ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
                  {0x49, 0},
                  {0x4a, 0}});
            sprite(g, 0, 0, 128, 128, 23, 47, 89, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
            const uint32_t w = 7, h = 9, x = 13, y = 5, bp = base + 5;
            const uint32_t bits = format == gsr::PSM_CT32                                                         ? 32
                                  : format == gsr::PSM_CT24                                                       ? 24
                                  : format == gsr::PSM_CT16                                                       ? 16
                                  : (format == gsr::PSM_T4 || format == gsr::PSM_T4HL || format == gsr::PSM_T4HH) ? 4
                                                                                                                  : 8;
            std::vector<uint8_t> bytes((w * h * bits + 7) / 8);
            for (size_t i = 0; i < bytes.size(); ++i)
                bytes[i] = uint8_t(i * 37 + 19);
            g.ad({{BITBLTBUF, uint64_t(bp) << 32 | 1ull << 48 | uint64_t(format) << 56},
                  {TRXPOS, uint64_t(x) << 32 | uint64_t(y) << 48},
                  {TRXREG, w | uint64_t(h) << 32},
                  {TRXDIR, 0}});
            g.image(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 16));
            const uint32_t prefix = std::min(w * h, 128 / bits);
            if (abandon)
                g.ad({{TRXDIR, 3}});
            else
                g.image(std::vector<uint8_t>(bytes.begin() + 16, bytes.end()));
            gs->submitGifPacket(GifPath::Path3, g.d.data(), uint32_t(g.d.size()));
            expectTrue(gs->stats().rtReadbacks == readbacksBefore, "partial image upload avoids a GPU readback");
            Gif read;
            read.ad({{BITBLTBUF, uint64_t(bp) | 1ull << 16 | uint64_t(format) << 24},
                     {TRXPOS, x | uint64_t(y) << 16},
                     {TRXREG, w | uint64_t(h) << 32},
                     {TRXDIR, 1}});
            gs->submitGifPacket(GifPath::Path3, read.d.data(), uint32_t(read.d.size()));
            expectTrue(gs->stats().rtReadbacks == readbacksBefore + (abandon ? 1 : 0),
                       "exact reads skip uploaded bits but read back untouched bits of an abandoned upload");
            gsr::LocalMemory reference;
            for (uint32_t yy = 0; yy < 128; ++yy)
                for (uint32_t xx = 0; xx < 128; ++xx)
                    reference.write(gsr::PSM_CT32, base, 2, xx, yy, 0x80592f17);
            for (uint32_t i = 0; i < (abandon ? prefix : w * h); ++i) {
                uint32_t value = 0;
                if (bits == 4)
                    value = (bytes[i / 2] >> ((i & 1) * 4)) & 15;
                else
                    for (uint32_t b = 0; b < bits / 8; ++b)
                        value |= uint32_t(bytes[i * (bits / 8) + b]) << (b * 8);
                reference.write(format, bp, 1, x + i % w, y + i / w, value);
            }
            Image image;
            if (!gs->captureFramebuffer(parent, 2, 0, 128, 128, image)) {
                ++g_fail;
                return;
            }
            bool matches = true;
            for (uint32_t yy = 0; yy < 128 * cfg.scale; ++yy)
                for (uint32_t xx = 0; xx < 128 * cfg.scale; ++xx) {
                    uint32_t actual;
                    std::memcpy(&actual, image.rgba.data() + (size_t(yy) * image.width + xx) * 4, 4);
                    const uint32_t expected = reference.read(gsr::PSM_CT32, base, 2, xx / cfg.scale, yy / cfg.scale);
                    if (matches && (actual & 0xffffff) != (expected & 0xffffff))
                        std::printf("first mismatch %u,%u actual=%08x expected=%08x\n", xx, yy, actual, expected);
                    matches &= (actual & 0xffffff) == (expected & 0xffffff); // screenshots deliberately force alpha=255
                }
            if (!matches)
                std::printf("partial upload mismatch psm=%x abandon=%u scale=%u\n", format, abandon, cfg.scale);
            expectTrue(matches, "partial upload preserves every untouched GPU bit, including an abandoned prefix");
            gs->flushToMemory();
            bool rawMatches = true;
            for (uint32_t yy = 0; yy < 128; ++yy)
                for (uint32_t xx = 0; xx < 128; ++xx)
                    rawMatches &=
                        gs->readVram(gsr::PSM_CT32, base, 2, xx, yy) == reference.read(gsr::PSM_CT32, base, 2, xx, yy);
            expectTrue(rawMatches, "full VRAM readback preserves all channels, including alpha and untouched bits");
        }
    // The previous reads train the small-target prefetch. Multiple draws must
    // publish the latest version, and a later CPU upload must invalidate it.
    Gif redraw;
    redraw.ad({{FRAME_1, parent | (2ull << 16)}});
    sprite(redraw, 0, 0, 128, 128, 200, 11, 22, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
    sprite(redraw, 0, 0, 32, 32, 33, 44, 55, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
    gs->submitGifPacket(GifPath::Path3, redraw.d.data(), uint32_t(redraw.d.size()));
    gs->flushToMemory();
    expectTrue(gs->readVram(gsr::PSM_CT32, base, 2, 10, 10) == 0x80372c21 &&
                   gs->readVram(gsr::PSM_CT32, base, 2, 80, 80) == 0x80160bc8,
               "small-target readback uses the latest draw, including untouched pixels of earlier draws");
    Gif refresh;
    sprite(refresh, 0, 0, 128, 64, 9, 8, 7, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
    refresh.ad(
        {{BITBLTBUF, uint64_t(base) << 32 | 2ull << 48}, {TRXPOS, 0}, {TRXREG, 16ull | 16ull << 32}, {TRXDIR, 0}});
    refresh.image(std::vector<uint8_t>(16 * 16 * 4, 91));
    refresh.ad({{TRXPOS, 96ull << 48}, {TRXREG, 8ull | 8ull << 32}, {TRXDIR, 0}});
    refresh.image(std::vector<uint8_t>(8 * 8 * 4, 68));
    gs->submitGifPacket(GifPath::Path3, refresh.d.data(), uint32_t(refresh.d.size()));
    Image refreshed;
    gs->captureFramebuffer(parent, 2, 0, 128, 128, refreshed); // refresh the disjoint CPU-written row
    const auto beforeRead = gs->stats().rtReadbacks;
    Gif paletteRead;
    paletteRead.ad({{BITBLTBUF, base | 2ull << 16}, {TRXPOS, 0}, {TRXREG, 16ull | 16ull << 32}, {TRXDIR, 1}});
    gs->submitGifPacket(GifPath::Path3, paletteRead.d.data(), uint32_t(paletteRead.d.size()));
    expectTrue(gs->stats().rtReadbacks == beforeRead,
               "refreshing a disjoint CPU row retains the proof that uploaded palette blocks are current");
    expectTrue(gs->readVram(gsr::PSM_CT32, base, 2, 0, 0) == 0x5b5b5b5b &&
                   gs->readVram(gsr::PSM_CT32, base, 2, 0, 96) == 0x44444444,
               "palette and disjoint row refresh keep their exact CPU values");
    for (const uint32_t format : {gsr::PSM_CT24, gsr::PSM_T4}) {
        const uint32_t bits = format == gsr::PSM_CT24 ? 24 : 4;
        std::vector<uint8_t> bytes((7 * 9 * bits + 7) / 8);
        for (size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = uint8_t(i * 29 + 7);
        Gif first;
        sprite(first, 0, 0, 128, 128, 23, 47, 89, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        first.ad({{BITBLTBUF, uint64_t(base + 5) << 32 | 1ull << 48 | uint64_t(format) << 56},
                  {TRXPOS, 13ull << 32 | 5ull << 48},
                  {TRXREG, 7ull | 9ull << 32},
                  {TRXDIR, 0}});
        first.image(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 16));
        gs->submitGifPacket(GifPath::Path3, first.d.data(), uint32_t(first.d.size()));
        gs->flushToMemory(); // the upload is still active, including CT24's partial next pixel
        Gif tail;
        tail.image(std::vector<uint8_t>(bytes.begin() + 16, bytes.end()));
        gs->submitGifPacket(GifPath::Path3, tail.d.data(), uint32_t(tail.d.size()));
        gsr::LocalMemory reference;
        for (uint32_t y = 0; y < 128; ++y)
            for (uint32_t x = 0; x < 128; ++x)
                reference.write(gsr::PSM_CT32, base, 2, x, y, 0x80592f17);
        for (uint32_t i = 0; i < 63; ++i) {
            const uint32_t value =
                bits == 4 ? (bytes[i / 2] >> ((i & 1) * 4)) & 15
                          : uint32_t(bytes[i * 3]) | uint32_t(bytes[i * 3 + 1]) << 8 | uint32_t(bytes[i * 3 + 2]) << 16;
            reference.write(format, base + 5, 1, 13 + i % 7, 5 + i / 7, value);
        }
        Image image;
        const bool captured = gs->captureFramebuffer(parent, 2, 0, 128, 128, image);
        bool gpuMatches = captured, cpuMatches = true;
        for (uint32_t y = 0; y < 128; ++y)
            for (uint32_t x = 0; x < 128; ++x) {
                const uint32_t expected = reference.read(gsr::PSM_CT32, base, 2, x, y);
                cpuMatches &= gs->readVram(gsr::PSM_CT32, base, 2, x, y) == expected;
                if (captured) {
                    uint32_t actual;
                    std::memcpy(&actual, image.rgba.data() + (size_t(y * cfg.scale) * image.width + x * cfg.scale) * 4,
                                4);
                    gpuMatches &= (actual & 0xffffff) == (expected & 0xffffff);
                }
            }
        expectTrue(cpuMatches, "readback during an active upload preserves its prefix and remaining stream bytes");
        expectTrue(gpuMatches, "an upload completed after an intermediate readback still reaches the GPU");
    }
}

static void localCopyTest(Config cfg) {
    cfg.textureUpscale = 1;
    cfg.textureFilter = 1;
    cfg.smoothMenuHighlight = false;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    const int plain = (int)mkPrim(6, 0, 0, 0, 0, 0);
    const uint32_t srcPage = 0x100, dstPage = 0x180, srcBp = srcPage * 32, dstBp = dstPage * 32;
    Gif g;
    g.ad({{FRAME_1, srcPage | (2ull << 16)},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 127ull << 16 | 127ull << 48},
          {PRMODECONT, 1},
          {COLCLAMP, 1},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {0x49, 0},
          {0x4a, 0}});
    sprite(g, 0, 0, 128, 128, 200, 0, 0, 128, 0, plain);
    // both frame buffers exist before the copy, as in the game
    g.ad({{FRAME_1, dstPage | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 127ull << 48}});
    sprite(g, 0, 0, 128, 128, 0, 200, 0, 128, 0, plain);
    const auto copy = [&](uint32_t from, uint32_t to) {
        g.ad({{BITBLTBUF, (uint64_t)from | (2ull << 16) | ((uint64_t)to << 32) | (2ull << 48)},
              {TRXPOS, 0},
              {TRXREG, 128ull | (128ull << 32)},
              {TRXDIR, 2}});
    };
    copy(srcBp, srcBp); // onto itself: nothing to do
    copy(srcBp, dstBp);
    // the destination keeps working as a target: a blue patch drawn over part of the copy
    g.ad({{FRAME_1, dstPage | (2ull << 16)}, {SCISSOR_1, 127ull << 16 | 127ull << 48}});
    sprite(g, 0, 0, 32, 32, 0, 0, 200, 128, 0, plain);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    const int s = (int)cfg.scale;
    Image image;
    if (!gs->captureFramebuffer(dstPage, 2, 0, 128, 128, image)) {
        ++g_fail;
        return;
    }
    expectPixel(image, 64 * s, 64 * s, 200, 0, 0, 1, "copied target shows the source");
    expectPixel(image, 16 * s, 16 * s, 0, 0, 200, 1, "copied target keeps working as a target");
    gs->flushToMemory();
    ++g_checks;
    if (gs->readVram(0, dstBp, 2, 100, 100) != 0x800000c8u || gs->readVram(0, srcBp, 2, 100, 100) != 0x800000c8u) {
        std::printf("  [FAIL] copy reaches memory at the destination, source unchanged\n");
        ++g_fail;
    } else {
        std::printf("  [ok] copy reaches memory at the destination, source unchanged\n");
    }
    ++g_checks;
    if (gs->readVram(0, dstBp, 2, 8, 8) != 0x80c80000u) {
        std::printf("  [FAIL] patch drawn over the copy reaches memory\n");
        ++g_fail;
    } else {
        std::printf("  [ok] patch drawn over the copy reaches memory\n");
    }
    expectTrue(gs->stats().rtGpuCopies == 1, "the frame copy was done on the GPU, the self copy skipped");
}

static void rtOverlapTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("overlapping render targets sampled as texture (scale %u)\n", cfg.scale);
    Gif g;
    g.ad({{FRAME_1, 0x20ull | (2ull << 16)},
          {ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 127ull << 16 | (127ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {TEXA, 0x80 | (0x80ull << 32)}});
    g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
    auto fill = [&](uint32_t fbp, uint32_t fbw, float size, uint8_t r, uint8_t gg, uint8_t b) {
        g.ad({{FRAME_1, (uint64_t)fbp | ((uint64_t)fbw << 16)}});
        g.tag(2, true, false, 0, 0, 2, 0x51);
        g.qw(r | ((uint64_t)gg << 32), b | (0x80ull << 32));
        g.qw(xy(0, 0), 0);
        g.qw(r | ((uint64_t)gg << 32), b | (0x80ull << 32));
        g.qw(xy(size, size), 0);
    };
    fill(0x20, 2, 128, 0, 0, 255); // older 128 wide target: blue
    fill(0x28, 2, 128, 255, 0,
         0); // shadow-map like target 8 pages (= 128 rows) further: red, lies inside the older one's memory
    fill(0, 1, 64, 0, 0, 0); // 64x64 destination, black
    g.ad({{TEX1_1, 0},
          {CLAMP_1, 0},
          {TEX0_1, mkTex0(0x28u * 32u, 2, 0, 7, 7, 0, 1, 0, 0, 0, 0, 0)},
          {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
    sprite(g, 0, 0, 64, 64, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 128, 128);
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    gs->writePriv(0x12000000, 1);
    gs->writePriv(0x12000070, 0ull | (1ull << 9));
    gs->writePriv(0x12000080, (63ull * 4 + 3) << 32 | (63ull << 44) | (3ull << 23));
    gs->vsync(true);
    Image img;
    if (!gs->captureDisplay(img)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    expectPixel(img, 20 * (int)cfg.scale, 20 * (int)cfg.scale, 255, 0, 0, 3,
                "texture comes from the target at its exact base");
}

// Issue 6: the game renders shadows, distant characters and the orb liquid into small targets anywhere in its texture
// memory and later reuses that memory for uploaded textures. A target object outlives the reuse and is allocated with
// 512 rows, so an uploaded texture often starts on a page inside an old target. It must be decoded from memory: the
// target only mirrors it at native resolution, and a texture that runs past the last target row lost its lower part
// (the HUD atlas at row 480 of a 512 row target: the health orb was drawn empty). A drawn target is still sampled.
static void staleTargetTextureTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("uploaded textures inside an old render target (scale %u)\n", cfg.scale);
    const int sc = (int)cfg.scale;
    auto setup = [&](Gif& g) {
        g.ad({{ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 127ull << 16 | (127ull << 48)},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1},
              {TEXA, 0x80 | (0x80ull << 32)}});
    };
    auto fill = [&](Gif& g, uint32_t fbp, uint32_t fbw, float size, uint8_t r, uint8_t gg, uint8_t b) {
        g.ad({{FRAME_1, (uint64_t)fbp | ((uint64_t)fbw << 16)}, {PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
        g.tag(2, true, false, 0, 0, 2, 0x51);
        g.qw(r | ((uint64_t)gg << 32), b | (0x80ull << 32));
        g.qw(xy(0, 0), 0);
        g.qw(r | ((uint64_t)gg << 32), b | (0x80ull << 32));
        g.qw(xy(size, size), 0);
    };
    // 128 x 128 CT32 image: upper half one colour, lower half another
    auto halves = [](uint32_t top, uint32_t bottom) {
        std::vector<uint8_t> px(128 * 128 * 4);
        for (uint32_t y = 0; y < 128; ++y)
            for (uint32_t x = 0; x < 128; ++x) {
                const uint32_t c = y < 64 ? top : bottom;
                std::memcpy(&px[(y * 128 + x) * 4], &c, 4);
            }
        return px;
    };
    auto show = [&](Gif& g, uint32_t tbp) { // the whole texture on the 64 x 64 display target
        fill(g, 0, 1, 64, 0, 0, 0);
        g.ad({{TEX1_1, 0},
              {CLAMP_1, 0},
              {TEX0_1, mkTex0(tbp, 2, 0, 7, 7, 0, 1, 0, 0, 0, 0, 0)},
              {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
        sprite(g, 0, 0, 64, 64, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 128, 128);
    };
    auto present = [&](Image& img) {
        gs->writePriv(0x12000000, 1);
        gs->writePriv(0x12000070, 0ull | (1ull << 9));
        gs->writePriv(0x12000080, (63ull * 4 + 3) << 32 | (63ull << 44) | (3ull << 23));
        gs->vsync(true);
        return gs->captureDisplay(img);
    };
    const uint32_t kGreen = 0x8000ff00u, kRed = 0x800000ffu, kWhite = 0x80ffffffu;
    Image img;
    {
        // An old target at page 0x20 (blue, rows 0..127 drawn). The texture starts 30 pages further: row 480 of the
        // target's 512, so its rows 32..127 lie past the target.
        Gif g;
        setup(g);
        fill(g, 0x20, 2, 128, 0, 0, 255);
        uploadImage(g, 0x20u * 32u + 30u * 32u, 2, 0, 0, 0, 128, 128, halves(kGreen, kRed));
        show(g, 0x20u * 32u + 30u * 32u);
        const uint64_t before = gs->stats().rtSamples;
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        if (!present(img)) {
            ++g_fail;
            std::printf("  capture failed\n");
            return;
        }
        expectPixel(img, 32 * sc, 8 * sc, 0, 255, 0, 3, "texture inside an old target: rows inside it");
        expectPixel(img, 32 * sc, 56 * sc, 255, 0, 0, 3, "texture inside an old target: rows past its end");
        expectTrue(gs->stats().rtSamples == before, "texture inside an old target is decoded from memory");
    }
    {
        // The game reuses the old target's own base for an uploaded texture.
        Gif g;
        setup(g);
        uploadImage(g, 0x20u * 32u, 2, 0, 0, 0, 128, 128, halves(kWhite, kGreen));
        show(g, 0x20u * 32u);
        const uint64_t before = gs->stats().rtSamples;
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        if (!present(img)) {
            ++g_fail;
            return;
        }
        expectPixel(img, 32 * sc, 8 * sc, 255, 255, 255, 3, "texture uploaded over an old target: upper half");
        expectPixel(img, 32 * sc, 56 * sc, 0, 255, 0, 3, "texture uploaded over an old target: lower half");
        expectTrue(gs->stats().rtSamples == before, "texture uploaded over an old target is decoded from memory");
    }
    {
        // Drawing into it again makes it a render target again: sampled from the GPU copy.
        Gif g;
        setup(g);
        fill(g, 0x20, 2, 128, 255, 0, 255);
        show(g, 0x20u * 32u);
        const uint64_t before = gs->stats().rtSamples;
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        if (!present(img)) {
            ++g_fail;
            return;
        }
        expectPixel(img, 32 * sc, 32 * sc, 255, 0, 255, 3, "drawn target sampled as a texture");
        expectTrue(gs->stats().rtSamples > before, "drawn target is sampled from the GPU copy");
    }
    {
        // Rows that were read back hold draws; an upload that is patched into the target while it is dirty in other
        // rows replaces them with the uploaded image. The texture must then be decoded, not sampled from the mirror.
        Gif a;
        setup(a);
        fill(a, 0x20, 2, 128, 0, 0, 255);
        gs->submitGifPacket(GifPath::Path3, a.d.data(), (uint32_t)a.d.size());
        (void)gs->readVram(0, 0x20u * 32u, 2, 0, 0); // reads the target back: its rows now hold read back draws
        Gif g;
        setup(g);
        // Dirty again in the first page row only (a shaded triangle: a solid fill of a clean target is mirrored into
        // memory instead and leaves it clean).
        g.ad({{FRAME_1, 0x20ull | (2ull << 16)}});
        g.tag(3, true, true, mkPrim(3, 1, 0, 0, 0, 0), 0, 2, 0x51);
        g.qw(255, 0 | (0x80ull << 32));
        g.qw(xy(0, 0), 0);
        g.qw(0 | (255ull << 32), 0 | (0x80ull << 32));
        g.qw(xy(64, 0), 0);
        g.qw(0, 255 | (0x80ull << 32));
        g.qw(xy(0, 24), 0);
        uploadImage(g, 0x20u * 32u, 2, 0, 0, 0, 128, 128, halves(kWhite, kGreen));
        show(g, 0x20u * 32u);
        const uint64_t before = gs->stats().rtSamples, uploadsBefore = gs->stats().targetUploads;
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        if (!present(img)) {
            ++g_fail;
            return;
        }
        expectTrue(gs->stats().targetUploads > uploadsBefore, "upload patched into the dirty target (no readback)");
        expectPixel(img, 32 * sc, 8 * sc, 255, 255, 255, 3, "upload over read back rows: upper half");
        expectPixel(img, 32 * sc, 56 * sc, 0, 255, 0, 3, "upload over read back rows: lower half");
        expectTrue(gs->stats().rtSamples == before, "upload over read back rows of a dirty target is decoded");
    }
    {
        // The game stops drawing into the target and uploads a texture over its upper half one frame later, while the
        // GPU may still be busy with the copy made for the readback: patched or read back, the texture must come from
        // memory and the lower half must keep the drawing.
        int wrongTexture = 0, wrongDrawing = 0, sampled = 0;
        for (uint32_t turn = 0; turn < 24; ++turn) {
            const uint8_t shade = (uint8_t)(100 + turn * 6);
            Gif a;
            setup(a);
            fill(a, 0x20, 2, 128, 0, 0, shade);
            a.ad({{FRAME_1, 0x20ull | (2ull << 16)}}); // a shaded triangle leaves the target owned by the GPU
            a.tag(3, true, true, mkPrim(3, 1, 0, 0, 0, 0), 0, 2, 0x51);
            a.qw(shade, 0 | (0x80ull << 32));
            a.qw(xy(0, 0), 0);
            a.qw(shade, 0 | (0x80ull << 32));
            a.qw(xy(256, 0), 0);
            a.qw(shade, 0 | (0x80ull << 32));
            a.qw(xy(0, 256), 0);
            gs->submitGifPacket(GifPath::Path3, a.d.data(), (uint32_t)a.d.size());
            for (int idle = 0; idle < 2; ++idle) {
                Gif b;
                setup(b);
                for (int k = 0; k < 40; ++k)
                    fill(b, 0, 1, 64, 10, 10, 10);
                gs->submitGifPacket(GifPath::Path3, b.d.data(), (uint32_t)b.d.size());
                gs->vsync(true);
            }
            const uint32_t colour = 0x80000000u | ((turn * 9 + 20) << 8) | 200u;
            std::vector<uint8_t> px(128 * 64 * 4);
            for (size_t p = 0; p < px.size(); p += 4)
                std::memcpy(&px[p], &colour, 4);
            Gif g;
            setup(g);
            uploadImage(g, 0x20u * 32u, 2, 0, 0, 0, 128, 64, px);
            fill(g, 0, 1, 64, 0, 0, 0);
            g.ad({{TEX1_1, 0},
                  {CLAMP_1, 0},
                  {TEX0_1, mkTex0(0x20u * 32u, 2, 0, 7, 6, 0, 1, 0, 0, 0, 0, 0)},
                  {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
            sprite(g, 0, 0, 64, 64, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 128, 64);
            const uint64_t before = gs->stats().rtSamples;
            gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
            sampled += gs->stats().rtSamples != before;
            if (!present(img)) {
                ++g_fail;
                return;
            }
            const uint8_t* const at = &img.rgba[(size_t(32 * sc) * img.width + 32 * sc) * 4];
            wrongTexture += std::abs(at[0] - 200) > 3 || std::abs(at[1] - int(turn * 9 + 20)) > 3 || at[2] > 3;
            wrongDrawing += (gs->readVram(0, 0x20u * 32u, 2, 20, 100) & 0xFFFFFFu) != shade ||
                            (gs->readVram(0, 0x20u * 32u, 2, 20, 20) & 0xFFFFFFu) != (colour & 0xFFFFFFu);
        }
        expectTrue(sampled == 0, "texture uploaded over a target just abandoned is decoded from memory");
        expectTrue(wrongTexture == 0, "texture uploaded over a target just abandoned is shown");
        expectTrue(wrongDrawing == 0, "drawing beside that texture reaches memory unchanged");
    }
}

// A small scratch target is allocated with 512 rows but the game draws only its first 64 or 128; the rows below are
// texture memory it uploads to all the time. Those rows are refreshed on the GPU only when a use needs them
// (rt_sync_rows.h). Checked here: an upload below the drawn rows costs no refresh while nothing looks at it; rows a
// later draw pulls into the target's dirty range are current before a readback writes that range to memory; a
// blended draw over uploaded rows blends with the upload.
static void lazyTargetRowsTest(Config cfg) {
    cfg.textureUpscale = 1;
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("scratch target rows refreshed on demand (scale %u)\n", cfg.scale);
    auto setup = [&](Gif& g) {
        g.ad({{ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1},
              {TEXA, 0x80 | (0x80ull << 32)}});
    };
    // A shaded triangle in the pixel rows y .. y + 23 of the target (a solid fill of a clean target would be mirrored
    // into memory and leave it clean).
    auto shade = [&](Gif& g, uint32_t fbp, uint32_t y, uint32_t scissorY0, uint32_t scissorY1) {
        g.ad({{FRAME_1, (uint64_t)fbp | (2ull << 16)},
              {SCISSOR_1, 127ull << 16 | ((uint64_t)scissorY0 << 32) | ((uint64_t)scissorY1 << 48)}});
        g.tag(3, true, true, mkPrim(3, 1, 0, 0, 0, 0), 0, 2, 0x51);
        g.qw(255, 0 | (0x80ull << 32));
        g.qw(xy(0, (float)y), 0);
        g.qw(0 | (255ull << 32), 0 | (0x80ull << 32));
        g.qw(xy(64, (float)y), 0);
        g.qw(0, 255 | (0x80ull << 32));
        g.qw(xy(0, (float)y + 24), 0);
    };
    auto halves = [](uint32_t top, uint32_t bottom) {
        std::vector<uint8_t> px(128 * 128 * 4);
        for (uint32_t y = 0; y < 128; ++y)
            for (uint32_t x = 0; x < 128; ++x) {
                const uint32_t c = y < 64 ? top : bottom;
                std::memcpy(&px[(y * 128 + x) * 4], &c, 4);
            }
        return px;
    };
    const uint32_t kGreen = 0x8000ff00u, kRed = 0x800000ffu;
    // Draws are batched until the state changes: a one pixel sprite into another target ends the batch before it, so
    // the counters read after a packet include that packet's draws.
    const auto submit = [&](Gif& g) {
        g.ad({{FRAME_1, 0x1f0ull | (1ull << 16)}, {SCISSOR_1, 0}, {ALPHA_1, 0}});
        sprite(g, 0, 0, 1, 1, 0, 0, 0, 0x80, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    };
    {
        // Rows 0..23 dirty, an upload to rows 256..383, then a draw into rows 448..471: the dirty range becomes
        // 0..472 and the readback of it must not write the target's old rows 256..383 over the upload.
        const uint32_t fbp = 0x40, texture = (fbp + 16u) * 32u;
        Gif a;
        setup(a);
        shade(a, fbp, 0, 0, 127);
        submit(a);
        Gif b;
        setup(b);
        uploadImage(b, texture, 2, 0, 0, 0, 128, 128, halves(kGreen, kRed));
        shade(b, fbp, 448, 448, 479);
        submit(b);
        expectTrue(gs->readVram(0, texture, 2, 5, 5) == kGreen, "upload inside a widened dirty range survives (top)");
        expectTrue(gs->readVram(0, texture, 2, 5, 100) == kRed,
                   "upload inside a widened dirty range survives (bottom)");
        expectTrue((gs->readVram(0, fbp * 32u, 2, 1, 449) & 0xffffffu) != 0, "the later draw reached memory");
        expectTrue((gs->readVram(0, fbp * 32u, 2, 1, 1) & 0xffffffu) != 0, "the first draw reached memory");
    }
    {
        const uint32_t fbp = 0x80, texture = (fbp + 16u) * 32u;
        Gif a;
        setup(a);
        shade(a, fbp, 0, 0, 127);
        submit(a);
        Gif b;
        setup(b);
        uploadImage(b, texture, 2, 0, 0, 0, 128, 128, halves(kGreen, kRed));
        shade(b, fbp, 40, 0, 127);
        const uint64_t before = gs->stats().rtUploads;
        submit(b);
        std::printf("  row refreshes for an upload below the drawn rows: %llu\n",
                    (unsigned long long)(gs->stats().rtUploads - before));
        expectTrue(gs->stats().rtUploads == before, "upload below the drawn rows refreshes no target row");
        // A half transparent white sprite over the uploaded rows: the blend must see the upload.
        Gif c;
        setup(c);
        c.ad({{FRAME_1, (uint64_t)fbp | (2ull << 16)},
              {SCISSOR_1, 127ull << 16 | (256ull << 32) | (383ull << 48)},
              {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
        sprite(c, 0, 256, 128, 384, 255, 255, 255, 0x40, 0, (int)mkPrim(6, 0, 0, 0, 1, 0));
        const uint64_t beforeBlend = gs->stats().rtUploads;
        submit(c);
        expectTrue(gs->stats().rtUploads == beforeBlend + 4, "the blended draw refreshes exactly its four page rows");
        Image target;
        if (!gs->captureFramebuffer(fbp, 2, 0, 128, 512, target)) {
            ++g_fail;
            std::printf("  capture failed\n");
            return;
        }
        const int s = (int)cfg.scale;
        expectPixel(target, 20 * s, 270 * s, 127, 255, 127, 2, "blend over uploaded rows: white on green");
        expectPixel(target, 20 * s, 370 * s, 255, 127, 127, 2, "blend over uploaded rows: white on red");
        expectPixel(target, 100 * s, 100 * s, 0, 0, 0, 1, "rows between the draws keep their memory content");
        const uint32_t top = gs->readVram(0, texture, 2, 5, 5), bottom = gs->readVram(0, texture, 2, 5, 100);
        expectTrue(std::abs((int)(top & 255) - 127) <= 2 && ((top >> 8) & 255) == 255, "blend reached memory (top)");
        expectTrue((bottom & 255) == 255 && std::abs((int)((bottom >> 8) & 255) - 127) <= 2,
                   "blend reached memory (bottom)");
    }
}

// An image uploaded over rows of a drawn (GPU-owned) target is copied to the target at the internal scale: every
// scaled texel must be the native pixel it covers, alpha included, and the rows around it untouched. At scale 3 and
// above the rectangle is large enough for the GPU replication path (rt_upload_runs.h); GSR_RT_UPLOAD_GPU=0 takes the
// CPU path, which must give the same picture.
static void targetReplicationTest(Config cfg) {
    for (uint32_t scale : {1u, 2u, 3u, 4u, 8u}) {
        cfg.scale = scale;
        cfg.textureUpscale = 1;
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        constexpr uint32_t fbp = 0x100, base = fbp * 32;
        Gif g;
        g.ad({{FRAME_1, fbp | 1ull << 16},
              {ZBUF_1, 140ull | 1ull << 32},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 0, 0, 0, 0, 0, 1, 1)},
              {0x49, 0},
              {0x4a, 0}});
        sprite(g, 0, 0, 64, 64, 10, 20, 30, 0x40, 0, (int)mkPrim(6, 0, 0, 0, 0, 0)); // the target is GPU-owned now
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        std::vector<uint8_t> image(64 * 32 * 4);
        for (uint32_t y = 0; y < 32; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                uint8_t* p = image.data() + (size_t(y) * 64 + x) * 4;
                p[0] = uint8_t(x * 4 + 1);
                p[1] = uint8_t(y * 8 + 2);
                p[2] = uint8_t((x ^ y) * 3);
                p[3] = uint8_t(x + y);
            }
        Gif up;
        uploadImage(up, base, 1, 0, 0, 32, 64, 32, image);
        gs->submitGifPacket(GifPath::Path3, up.d.data(), (uint32_t)up.d.size());
        Image target;
        if (!gs->captureFramebuffer(fbp, 1, 0, 64, 64, target) || target.width != 64 * scale) {
            expectTrue(false, "target captured");
            continue;
        }
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 64 * scale; ++y)
            for (uint32_t x = 0; x < 64 * scale; ++x) {
                const uint32_t nx = x / scale, ny = y / scale;
                const uint8_t* got = target.rgba.data() + (size_t(y) * target.width + x) * 4;
                uint8_t want[3] = {10, 20, 30};
                if (ny >= 32) {
                    const uint8_t* p = image.data() + (size_t(ny - 32) * 64 + nx) * 4;
                    want[0] = p[0], want[1] = p[1], want[2] = p[2];
                }
                wrong += got[0] != want[0] || got[1] != want[1] || got[2] != want[2];
            }
        char what[120];
        std::snprintf(what, sizeof what,
                      "scale %u: every scaled texel of an uploaded rectangle is its native pixel (%u wrong)", scale,
                      wrong);
        expectTrue(wrong == 0, what);
        bool alpha = true;
        for (uint32_t y = 32; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                const uint8_t* p = image.data() + (size_t(y - 32) * 64 + x) * 4;
                const uint32_t pixel = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
                alpha &= gs->readVram(PSM_CT32, base, 1, x, y) == pixel;
            }
        expectTrue(alpha, "the uploaded pixels read back from memory unchanged, alpha included");
    }
}

// The game draws a 4 x 4 constant colour probe into a 64 pixel wide target on the last page of GS memory (page 0x1ff)
// and reads 32 x 32 pixels of it back to the EE every frame in some views. The target object is 64 rows tall there,
// more than memory has, which used to rule out the exact CPU mirror of the sprite: every read waited for the GPU.
static void lastPageMirrorTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("constant sprite on the last memory page (scale %u)\n", cfg.scale);
    Gif g;
    g.ad({{ZBUF_1, 140ull | (1ull << 32)},
          {XYOFFSET_1, kOfs},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {FRAME_1, 0x1ffull | (1ull << 16)},
          {SCISSOR_1, 31ull << 16 | (31ull << 48)}});
    sprite(g, 0, 0, 4, 4, 10, 20, 30, 0x80, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
    g.ad({{FRAME_1, 0x1f0ull | (1ull << 16)}, {SCISSOR_1, 0}}); // another target: ends the batch above
    sprite(g, 0, 0, 1, 1, 0, 0, 0, 0x80, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
    gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    const uint64_t before = gs->stats().rtReadbacks;
    expectTrue(gs->readVram(0, 0x1ffu * 32u, 1, 1, 1) == 0x801e140au, "probe pixel read from memory");
    expectTrue(gs->readVram(0, 0x1ffu * 32u, 1, 3, 3) == 0x801e140au, "probe corner read from memory");
    expectTrue(gs->readVram(0, 0x1ffu * 32u, 1, 4, 4) == 0, "pixel outside the probe untouched");
    expectTrue(gs->stats().rtReadbacks == before, "reading the probe needs no GPU readback");
}

static void uploadImageTo(Renderer& gs) {
    Gif g;
    uploadImage(g, 0x100u * 32u, 1, 0, 0, 0, 16, 16, std::vector<uint8_t>(16 * 16 * 4, 33));
    gs.submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
}

// A lost graphics device must leave a renderer that reports the loss and ignores further work, on both backends, from
// one source. GSR_TEST_DEVICE_LOSS=1 makes the loss happen in frame 1:
// - WebGPU destroys its device at the end of that frame (wgpu-native ends the process on some calls to a lost device).
// - Direct3D 11 acts as if the device were removed at the site GSR_TEST_DEVICE_LOSS_SITE names (device_loss.h):
//   `frame` (end of the frame), `map` (the first draw Map of the frame), `texture` (the first texture creation of the
//   frame). `present` and `upscale` need a window and DLSS and are run in the game.
// Every frame draws kDraws separate textured draws, each with a texture uploaded that frame, so each frame creates
// textures and maps the vertex buffer. Stats::drawCalls is counted inside the backend's draw, so it shows where
// forwarding stopped: at the end of frame 1 (frame site, WebGPU), or right after the draw that found the loss.
static void deviceLossTest(Config cfg, const char* site) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("device loss on '%s', site %s\n", gs->adapterName().c_str(), site);
    constexpr uint32_t kDraws = 3;
    uint32_t serial = 0;
    const auto drawFrame = [&] {
        Gif g;
        g.ad({{PRMODECONT, 1},
              {FRAME_1, 0x100ull | (1ull << 16)},
              {ZBUF_1, 140ull | 1ull << 32},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | 63ull << 48},
              {TEST_1, mkTest(0, 0, 0, 0, 0, 0, 1, 1)},
              {TEX1_1, 0},
              {CLAMP_1, 1}});
        for (uint32_t i = 0; i < kDraws; ++i) {
            const uint32_t tbp = 0x2000 + i * 0x40;
            std::vector<uint8_t> texels(16 * 16 * 4, uint8_t(16 + (++serial % 200)));
            uploadImage(g, tbp, 1, 0, 0, 0, 16, 16, texels);
            g.ad({{TEXFLUSH, 0}, {TEX0_1, mkTex0(tbp, 1, 0, 4, 4, 1, 1, 0, 0, 0, 0, 0)}});
            sprite(g, float(i * 16), 0, float(i * 16 + 16), 16, 0x80, 0x80, 0x80, 0x80, 0,
                   (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 16, 16);
        }
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        gs->vsync(false);
    };
    drawFrame(); // frame 0
    expectTrue(!gs->deviceLost(), "the device is alive before the loss");
    const uint64_t perFrame = gs->stats().drawCalls;
    expectTrue(perFrame >= kDraws, "each frame draws its textured sprites");
    for (int i = 0; i < 4; ++i) // the loss happens in frame 1
        drawFrame();
    std::string reason;
    expectTrue(gs->deviceLost(&reason), "the renderer reports the lost device");
    expectTrue(!reason.empty(), "with a reason");
    const bool atFrameEnd = !std::strcmp(site, "frame");
#if defined(GSR_TEST_WEBGPU)
    const uint64_t expected = 2 * perFrame; // frames 0 and 1
    (void)atFrameEnd;
#else
    // Direct3D 11 reports plain words for the player (device_loss::plainWords).
    expectTrue(reason.find("DXGI") == std::string::npos && reason.find("0x") == std::string::npos,
               "the reason is in plain words");
    // A loss found in a draw stops forwarding right after that draw. A texture may be created on a worker thread (an
    // upscaled copy of an earlier frame's texture), and then the next forwarded call of frame 1 stops: any count
    // within frame 1 after its first draw.
    const bool onWorker = !std::strcmp(site, "texture");
    const uint64_t expected = atFrameEnd ? 2 * perFrame : perFrame + 1;
#endif
    char what[200];
#if !defined(GSR_TEST_WEBGPU)
    if (onWorker) {
        std::snprintf(what, sizeof what, "forwarding stopped within the frame of the loss (%llu draws, %llu to %llu)",
                      (unsigned long long)gs->stats().drawCalls, (unsigned long long)expected,
                      (unsigned long long)(2 * perFrame));
        expectTrue(gs->stats().drawCalls >= expected && gs->stats().drawCalls <= 2 * perFrame, what);
    } else
#endif
    {
        std::snprintf(what, sizeof what, "forwarding stopped where the loss was found (%llu draws, expected %llu)",
                      (unsigned long long)gs->stats().drawCalls, (unsigned long long)expected);
        expectTrue(gs->stats().drawCalls == expected, what);
    }
    // Everything a game frame does must now be harmless, and no draw reaches the backend.
    const uint64_t draws = gs->stats().drawCalls, decodes = gs->stats().textureDecodes;
    drawFrame();
    uploadImageTo(*gs);
    gs->flushToMemory();
    (void)gs->readVram(PSM_CT32, 0x100u * 32u, 1, 1, 1);
    Image image;
    expectTrue(!gs->captureFramebuffer(0x100, 1, 0, 64, 64, image), "captures fail instead of touching the device");
    gs->vsync(true);
    gs->vsync(false);
    drawFrame();
    expectTrue(gs->stats().drawCalls == draws && gs->stats().textureDecodes == decodes,
               "no draw or texture decode reaches the backend after the loss");
    expectTrue(gs->deviceLost(), "and it stays lost");
}

// Object-motion scopes (the runtime brackets every object's draws for the temporal upscaler) must not cost a draw
// call per object: three sprites with identical GS state under three scopes are one batch, and the picture is the
// one the three separate draws gave.
static void motionBatchTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("object-motion scopes inside a batch (scale %u)\n", cfg.scale);
    Gif setup;
    setup.ad({{ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1},
              {FRAME_1, 0x40ull | (2ull << 16)},
              {SCISSOR_1, 127ull << 16 | (127ull << 48)},
              {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
    gs->submitGifPacket(GifPath::Path3, setup.d.data(), (uint32_t)setup.d.size());
    const uint64_t before = gs->stats().drawCalls;
    const int blended = (int)mkPrim(6, 0, 0, 0, 1, 0); // blended: not a solid sprite the CPU mirror would take
    for (uint32_t object = 1; object <= 3; ++object) {
        ObjectMotionScope scope;
        scope.flags = ObjectMotionScope::Begin | ObjectMotionScope::Valid | ObjectMotionScope::TopologyStable;
        scope.objectId = object;
        scope.meshId = 7;
        gs->noteObjectMotion(scope);
        Gif g;
        const float x = 8.0f + 40.0f * (float)(object - 1);
        sprite(g, x, 8, x + 32, 40, (uint8_t)(60 * object), 20, 200, 0x80, 0, blended);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        scope.flags = ObjectMotionScope::End;
        gs->noteObjectMotion(scope);
    }
    Image target;
    if (!gs->captureFramebuffer(0x40, 2, 0, 128, 64, target)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    const int s = (int)cfg.scale;
    expectPixel(target, 20 * s, 20 * s, 60, 20, 200, 1, "first object's sprite");
    expectPixel(target, 60 * s, 20 * s, 120, 20, 200, 1, "second object's sprite");
    expectPixel(target, 100 * s, 20 * s, 180, 20, 200, 1, "third object's sprite");
    expectPixel(target, 44 * s, 20 * s, 0, 0, 0, 1, "gap between the sprites");
    std::printf("  draw calls for three scoped sprites: %llu\n", (unsigned long long)(gs->stats().drawCalls - before));
#if !defined(GSR_TEST_WEBGPU)
    expectTrue(gs->stats().drawCalls - before == 1, "three objects with identical state are one draw call");
#endif
}

// HUD clusters (hud_scale / hud_aspect_correct): sprites that overlap form one cluster (found from the previous frame)
// and share one anchor, so an orb's fill and its ring stay together. The ring is centre-anchored (its box straddles the
// middle zone), the fill alone would be left-anchored by its own centre.
static void hudClusterTest(Config cfg) {
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("HUD clusters share one anchor (scale %u)\n", cfg.scale);
    gs->setHudScaleX(0.5f);
    gs->setHudSize(1.0f);
    auto frame = [&]() {
        Gif g;
        g.ad({{FRAME_1, 0ull | (8ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 511ull << 16 | (511ull << 48)},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1},
              {TEXA, 0x80 | (0x80ull << 32)}});
        g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
        sprite(g, 0, 0, 512, 512, 0, 0, 0, 0x80, 0, (int)mkPrim(6, 0, 0, 0, 0, 0)); // full-frame clear: never touched
        sprite(g, 180, 200, 260, 280, 255, 0, 0, 0x80, 0, (int)mkPrim(6, 0, 0, 0, 0, 0)); // ring (red)
        sprite(g, 190, 220, 200, 240, 0, 0, 255, 0x80, 0,
               (int)mkPrim(6, 0, 0, 0, 0, 0)); // fill (blue), inside the ring
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        gs->writePriv(0x12000000, 1);
        gs->writePriv(0x12000070, 0ull | (8ull << 9));
        gs->writePriv(0x12000080, (2559ull << 32) | (511ull << 44) | (4ull << 23));
        gs->vsync(true);
    };
    frame(); // frame 1: the clusters are learned
    frame(); // frame 2: drawn with the clusters
    Image img;
    if (!gs->captureDisplay(img)) {
        ++g_fail;
        std::printf("  capture failed\n");
        return;
    }
    const int s = (int)cfg.scale;
    if (std::getenv("GSR_HUDTEST_DUMP")) {
        std::string row;
        for (int x = 150; x < 270; x += 4) {
            const uint8_t* px = &img.rgba[((size_t)(230 * s) * img.width + (size_t)(x * s)) * 4];
            row += px[0] > 128 ? 'R' : (px[2] > 128 ? 'B' : '.');
        }
        std::printf("  row y=230, x=150..270 step 4: %s  (hudSprites %llu, draws %llu)\n", row.c_str(),
                    (unsigned long long)gs->stats().hudSprites, (unsigned long long)gs->stats().drawCalls);
    }
    // centre anchored, x' = 256 + (x - 256) * 0.5: ring x 218..258, fill x 223..228 (y unchanged)
    expectPixel(img, 225 * s, 230 * s, 0, 0, 255, 3, "fill moved with its ring (centre anchor)");
    expectPixel(img, 220 * s, 230 * s, 255, 0, 0, 3, "ring is squeezed about the same anchor");
    expectPixel(img, 195 * s, 230 * s, 0, 0, 0, 3, "original x range is empty");
    expectPixel(img, 100 * s, 230 * s, 0, 0, 0, 3, "no left-anchored copy of the fill (would sit at x 95..100)");
    expectPixel(img, 10 * s, 10 * s, 0, 0, 0, 3, "full-frame clear untouched");
}

// The HUD orbs sit next to other artwork in their atlas. Forced filtering must preserve their edge texels.
static void hudAtlasBilinearTest(Config cfg) {
    cfg.textureFilter = 2;
    cfg.textureUpscale = 1;
    for (uint32_t scale : {1u, 2u}) {
        cfg.scale = scale;
        cfg.hardwareTextureFilter = scale > 1;
        auto gs = Renderer::create(cfg);
        if (!gs) {
            ++g_fail;
            continue;
        }
        constexpr uint32_t tbp = 0x2000;
        std::vector<uint8_t> atlas(64 * 64 * 4, 0xff);
        for (int y = 8; y < 24; ++y)
            for (int x = 8; x < 24; ++x) {
                const int i = (y * 64 + x) * 4;
                atlas[i + 1] = atlas[i + 2] = 0;
            }

        Gif g;
        uploadImage(g, tbp, 1, 0, 0, 0, 64, 64, atlas);
        g.ad({{FRAME_1, 8ull << 16},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 511ull << 16 | (511ull << 48)},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {TEX1_1, 0},
              {CLAMP_1, 5},
              {TEX0_1, mkTex0(tbp, 1, 0, 6, 6, 1, 1, 0, 0, 0, 0, 0)}});
        const int prim = (int)mkPrim(6, 0, 1, 0, 0, 1);
        sprite(g, 40, 440, 56, 456, 128, 128, 128, 128, 0, prim, 8.5f, 8.5f, 24.5f, 24.5f);
        sprite(g, 460, 440, 476, 456, 128, 128, 128, 128, 0, prim, 8.5f, 8.5f, 24.5f, 24.5f);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            ++g_fail;
            continue;
        }
        expectPixel(image, 56 * scale - 1, 445 * scale, 255, 0, 0, 1, "bilinear HUD atlas: right edge");
        expectPixel(image, 45 * scale, 456 * scale - 1, 255, 0, 0, 1, "bilinear HUD atlas: bottom edge");
        expectPixel(image, 476 * scale - 1, 456 * scale - 1, 255, 0, 0, 1, "bilinear HUD atlas: second sprite corner");
    }
}

// Issues #8 and #53: the game builds the colour ramp of its sky dome in a 64 x 64 raw 24-bit texture, writes only two
// bands of a few rows and point samples inside them. The other rows are whatever the video memory held before. With
// bilinear forced by the player the last written row blended with the memory next to it, which drew a dark or striped
// gradient along one side of every sky polygon. The game's own point sampling must stay for such a texture, and forced
// bilinear must still smooth ordinary ones.
static void skyRampFilterTest(Config cfg) {
    cfg.textureUpscale = 1;
    for (const uint32_t filter : {0u, 2u})
        for (const uint32_t psm : {0x01u, 0x00u}) { // PSMCT24, PSMCT32
            cfg.textureFilter = filter;
            cfg.scale = 2;
            auto gs = Renderer::create(cfg);
            if (!gs) {
                ++g_fail;
                continue;
            }
            constexpr uint32_t tbp = 0x2000;
            std::vector<uint8_t> ramp(64 * 64 * 4, 0); // uploaded as 32-bit words, which hold a 24-bit texture too
            for (int y : {0, 1, 2, 3, 4, 5, 6, 32, 33, 34, 35, 36, 37, 38})
                for (int x = 0; x < 64; ++x) {
                    const uint8_t fog[4] = {162, 174, 178, 128};
                    std::memcpy(&ramp[(static_cast<size_t>(y) * 64 + x) * 4], fog, 4);
                }
            Gif g;
            uploadImage(g, tbp, 1, 0, 0, 0, 64, 64, ramp);
            g.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull | (1ull << 32)},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | (511ull << 48)},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
                  {TEX1_1, 0},
                  {CLAMP_1, 5},
                  {TEX0_1, mkTex0(tbp, 1, psm, 6, 6, 1, 1, 0, 0, 0, 0, 0)}});
            // One sky polygon per band; V runs across it, from the first to the end of the last written row.
            auto polygon = [&](int top, int bottom, float v0, float v1) {
                g.tag(4, true, true, mkPrim(4, 0, 1, 0, 0, 1), 0, 3, 0x513);
                for (unsigned i = 0; i < 4; ++i) {
                    const float u = i & 2 ? 63.0f : 1.0f, v = i & 1 ? v1 : v0;
                    g.qw(static_cast<uint32_t>(u * 16) | (static_cast<uint64_t>(v * 16) << 32), 0);
                    g.qw(128 | (128ull << 32), 128 | (128ull << 32));
                    g.qw(xy(i & 1 ? 400 : 100, i & 2 ? bottom : top), 0);
                }
            };
            polygon(40, 200, 0.0f, 6.9375f);
            polygon(240, 400, 32.0f, 38.9375f);
            gs->submitGifPacket(GifPath::Path3, g.d.data(), static_cast<uint32_t>(g.d.size()));
            Image image;
            if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
                ++g_fail;
                continue;
            }
            int worst = 0;
            for (const int y : {120, 320})
                for (int x = 204; x < 796; ++x) {
                    const uint8_t* p = &image.rgba[(static_cast<size_t>(y) * 2 * image.width + x) * 4];
                    worst = std::max({worst, std::abs(p[0] - 162), std::abs(p[1] - 174), std::abs(p[2] - 178)});
                }
            std::printf("sky ramp, filter %u, %s: largest difference from the written colour %d\n", filter,
                        psm ? "24-bit" : "32-bit", worst);
            if (filter == 0 || psm == 0x01u)
                expectTrue(worst <= 1, "a sky polygon shows only the written rows of its ramp");
            else
                expectTrue(worst > 20, "forced bilinear still blends the rows of an ordinary texture");
        }
}

// Issue #57: the game projects a character's 128 x 128 silhouette onto the ground. A silhouette rendered at a higher
// internal resolution is sharp, so a filter with gaps between its samples prints every edge once per sample: a second
// shadow beside the first. Across an edge the shade must be one ramp without a level stretch in it.
static void projectedShadowTest(Config cfg) {
    cfg.textureUpscale = 1;
    for (const int scale : {1, 3, 5}) {
        cfg.scale = scale;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "projected shadow renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);
        constexpr uint32_t maskPage = 300, texelPixels = 20; // native pixels of ground per silhouette texel
        Gif g;
        auto quad = [&](int left, int right, uint32_t grey, uint32_t alpha, bool shadow) {
            const float q = 1.0f;
            g.tag(4, true, true, mkPrim(4, 0, shadow, 0, shadow, 0), 0, 3, 0x512);
            for (unsigned i = 0; i < 4; ++i) {
                const float u = 64.0f + (i & 1 ? 8.0f : -8.0f), v = i & 2 ? 96.0f : 32.0f;
                g.qw(fbits(u / 128.0f) | (static_cast<uint64_t>(fbits(v / 128.0f)) << 32), fbits(q));
                g.qw(grey | (static_cast<uint64_t>(grey) << 32), grey | (static_cast<uint64_t>(alpha) << 32));
                g.qw(xy(static_cast<float>(i & 1 ? right : left), i & 2 ? 512.0f : 0.0f), 1000);
            }
        };
        // The silhouette: black with coverage in alpha over its left half.
        g.ad({{FRAME_1, maskPage | (2ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 127ull << 16 | (127ull << 48)},
              {PRMODECONT, 1},
              {COLCLAMP, 1},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        quad(0, 128, 0, 0, false);
        quad(0, 64, 0, 64, false);
        // The ground, then the shadow pass with the game's state (gs_draw.inl, PF_PROJECTED_SHADOW).
        g.ad({{FRAME_1, 8ull << 16},
              {ZBUF_1, 140ull},
              {SCISSOR_1, 511ull << 16 | (511ull << 48)},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        quad(0, 512, 200, 128, false);
        g.ad({{ZBUF_1, 140ull | (1ull << 32)},
              {TEST_1, 0x5002d},
              {ALPHA_1, 0x44},
              {CLAMP_1, 5},
              {TEX1_1, 1 << 5 | 1 << 6},
              {TEX0_1, mkTex0(maskPage * 32, 2, 0, 7, 7, 1, 0, 0, 0, 0, 0, 0)}});
        quad(256 - 8 * static_cast<int>(texelPixels), 256 + 8 * static_cast<int>(texelPixels), 128, 128, true);
        gs->submitGifPacket(GifPath::Path3, g.d.data(), static_cast<uint32_t>(g.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "projected shadow readback");
            continue;
        }
        const int texel = static_cast<int>(texelPixels) * scale;
        const uint8_t* row = &image.rgba[static_cast<size_t>(256 * scale) * image.width * 4];
        auto red = [&](int x) { return static_cast<int>(row[static_cast<size_t>(x) * 4]); };
        const int dark = red(256 * scale - 4 * texel), light = red(256 * scale + 4 * texel);
        int level = 0, run = 0, ramp = 0;
        for (int x = 256 * scale - 4 * texel; x < 256 * scale + 4 * texel; ++x) {
            const bool inside = red(x) > dark + 6 && red(x) < light - 6;
            ramp += inside;
            run = inside && red(x) == red(x - 1) ? run + 1 : 0;
            level = std::max(level, run);
        }
        std::printf("projected shadow, scale %d: %d in shadow, %d lit, edge %.2f texels wide, longest level stretch "
                    "%.2f texels\n",
                    scale, dark, light, float(ramp) / texel, float(level) / texel);
        expectTrue(light == 200 && dark > 90 && dark < 110, "the projected shadow keeps its strength");
        expectTrue(float(ramp) / texel > 1.0f && float(ramp) / texel < 2.2f, "the projected shadow keeps a soft edge");
        expectTrue(float(level) / texel < 0.2f, "a projected shadow has one edge, not one per filter sample");
    }
}

// Replay a world-to-loading boundary before host menu state catches up.
// Loading foreground keeps one centre canvas regardless of gameplay HUD size.
static void loadingCanvasTest(Config cfg) {
    cfg.textureUpscale = 1;
    for (float aspect : {1.0f, 0.75f, 4.0f / 7.0f})
        for (float size : {0.65f, 1.0f, 1.5f})
            for (float offset : {0.0f, 110.0f}) {
                auto gs = Renderer::create(cfg);
                if (!gs) {
                    ++g_fail;
                    continue;
                }
                gs->setHudScaleX(aspect);
                gs->setHudSize(size);
                gs->setNativeMenu(false);
                gs->vsync(false); // setters take effect at the presentation boundary
                SceneGuideCamera world;
                world.flags = SceneGuideCamera::World;
                world.guiScreen = -1;
                gs->noteSceneCamera(world);
                SceneGuideCamera loading;
                loading.sourcePc = 0x43d340u;
                loading.guiScreen = 14;
                loading.flags = 0;
                std::memcpy(&loading.reserved, &offset, sizeof(offset));
                gs->noteSceneCamera(loading);
                Gif g;
                g.ad({{FRAME_1, 8ull << 16},
                      {ZBUF_1, 140ull | (1ull << 32)},
                      {XYOFFSET_1, kOfs},
                      {SCISSOR_1, 511ull << 16 | 511ull << 48},
                      {PRMODECONT, 1},
                      {COLCLAMP, 1},
                      {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
                sprite(g, 0, 0, 512, 512, 0, 0, 0, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
                sprite(g, 300, 460, 460, 470, 255, 0, 0, 128, 0, (int)mkPrim(6, 0, 0, 0, 0, 0));
                gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
                Image image;
                if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
                    ++g_fail;
                    continue;
                }
                const int left = int(256 + (300 - offset - 256) * aspect),
                          right = int(256 + (460 - offset - 256) * aspect), sc = int(cfg.scale);
                expectPixel(image, (left + 2) * sc, 465 * sc, 255, 0, 0, 1, "loading bar fixed left edge");
                expectPixel(image, (right - 2) * sc, 465 * sc, 255, 0, 0, 1, "loading bar fixed right edge");
                expectPixel(image, (left - 2) * sc, 465 * sc, 0, 0, 0, 1, "loading bar no gameplay anchor");
                expectPixel(image, (right + 2) * sc, 465 * sc, 0, 0, 0, 1, "loading bar no gameplay scaling");
            }
}

// Regression (issue 5 OotF runs, 2026-11-07): TEX1.MXL larger than the texture's size allows (a 1 x 1 texture with
// MXL 7, a 4 x 4 one with MXL 4) asked the GPU for more mip levels than the texture can have, and WebGPU stopped the
// game ("mip level count 8 is invalid, maximum allowed is 1"). Every size from 1 x 1 to 64 x 64, square and not, with
// every MXL 0..7, in CT32 and T8, native and upscaled: each draw must decode the number of levels the size allows and
// show the texture's colour.
static void mipChainLimitTest(Config cfg, uint32_t upscale) {
    cfg.textureUpscale = upscale;
    cfg.textureUpscaleSync = true;
    std::vector<TextureEvent> evs;
    cfg.onTexture = [&](const TextureEvent& e) { evs.push_back(e); };
    auto gs = Renderer::create(cfg);
    if (!gs) {
        ++g_fail;
        return;
    }
    std::printf("mip chain limit test (upscale %u)\n", upscale);
    const uint32_t tbp = 0x1000, cbp = 0x1800;
    // A 64 x 64 CT32 image and a T8 one (index 1 everywhere, CLUT entry 1 green) of one colour each: every level of
    // every chain (all MIPTBP entries point at the same base) samples that colour.
    std::vector<uint8_t> ct32(64 * 64 * 4);
    for (size_t i = 0; i < ct32.size(); i += 4) {
        ct32[i + 0] = 200;
        ct32[i + 1] = 40;
        ct32[i + 2] = 20;
        ct32[i + 3] = 0x80;
    }
    std::vector<uint8_t> t8(64 * 64, 1), clut(1024, 0);
    clut[swap34(1) * 4 + 1] = 180;
    clut[swap34(1) * 4 + 3] = 0x80;
    {
        Gif g;
        g.ad({{FRAME_1, (1ull << 16)},
              {ZBUF_1, 140ull | (1ull << 32)},
              {XYOFFSET_1, kOfs},
              {SCISSOR_1, 63ull << 16 | (63ull << 48)},
              {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)},
              {COLCLAMP, 1},
              {PRMODECONT, 1}});
        uploadImage(g, tbp, 1, 0x00, 0, 0, 64, 64, ct32);
        uploadImage(g, tbp + 0x200, 1, 0x13, 0, 0, 64, 64, t8);
        uploadImage(g, cbp, 1, 0x00, 0, 0, 16, 16, clut);
        g.ad({{TEXFLUSH, 0}});
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
    }
    const uint32_t sizes[][2] = {{0, 0}, {1, 1}, {2, 2}, {3, 3}, {6, 6}, {3, 0}, {0, 3}, {6, 1}, {2, 5}};
    uint32_t wrong = 0, cases = 0, colourWrong = 0;
    for (int psmKind = 0; psmKind < 2; ++psmKind)
        for (const auto& sz : sizes)
            for (uint32_t mxl = 0; mxl <= 7; ++mxl) {
                const uint32_t tw = sz[0], th = sz[1];
                const uint32_t base = psmKind ? tbp + 0x200 : tbp, psm = psmKind ? 0x13u : 0x00u;
                const uint64_t mip =
                    base | (1ull << 14) | ((uint64_t)base << 20) | (1ull << 34) | ((uint64_t)base << 40) | (1ull << 54);
                // MMIN 5 (linear mip linear), MMAG linear, L 0, K = 2: the sprite is minified so the chain is used
                const uint64_t tex1 = ((uint64_t)mxl << 2) | (1ull << 5) | (5ull << 6) | (32ull << 32);
                evs.clear();
                Gif g;
                g.ad({{TEX1_1, tex1},
                      {CLAMP_1, 0},
                      {0x34 /* MIPTBP1_1 */, mip},
                      {0x36 /* MIPTBP2_1 */, mip},
                      {TEX0_1, mkTex0(base, 1, psm, tw, th, 1, 1, cbp, 0, 0, 0, psmKind ? 1 : 0)},
                      {PRIM, mkPrim(6, 0, 1, 0, 0, 1)}});
                sprite(g, 0, 0, 16, 16, 0x80, 0x80, 0x80, 0x80, 0, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0,
                       (float)(4u << tw), (float)(4u << th)); // 4 texels per pixel: LOD 2 where the size has it
                gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
                gs->writePriv(0x12000000, 1);
                gs->writePriv(0x12000070, 0x00ull | (1ull << 9));
                gs->writePriv(0x12000080, (63ull * 4 + 3) << 32 | (63ull << 44) | (3ull << 23));
                gs->vsync(true);
                ++cases;
                const uint32_t want = textureMipLevelMax(tw, th, mxl) + 1;
                if (evs.empty() || evs.back().mipLevels != want) {
                    if (wrong++ < 8)
                        std::printf("    %s %ux%u MXL %u: %u levels decoded, want %u\n", psmKind ? "T8" : "CT32",
                                    1u << tw, 1u << th, mxl, evs.empty() ? 0u : evs.back().mipLevels, want);
                }
                Image img;
                if (!gs->captureDisplay(img)) {
                    ++colourWrong;
                    continue;
                }
                const uint8_t* p = &img.rgba[((size_t)8 * cfg.scale * img.width + 8 * cfg.scale) * 4];
                const int r = psmKind ? 0 : 200, gg = psmKind ? 180 : 40, b = psmKind ? 0 : 20;
                if (std::abs(p[0] - r) > 6 || std::abs(p[1] - gg) > 6 || std::abs(p[2] - b) > 6) {
                    if (colourWrong++ < 8)
                        std::printf("    %s %ux%u MXL %u: drew (%u,%u,%u), want (%d,%d,%d)\n", psmKind ? "T8" : "CT32",
                                    1u << tw, 1u << th, mxl, p[0], p[1], p[2], r, gg, b);
                }
            }
    char what[160];
    std::snprintf(what, sizeof what, "%u size x MXL draws decode the levels the size allows (%u wrong)", cases, wrong);
    expectTrue(wrong == 0, what);
    std::snprintf(what, sizeof what, "%u size x MXL draws show the texture colour (%u wrong)", cases, colourWrong);
    expectTrue(colourWrong == 0, what);
    expectTrue(gs->stats().texMipClamped > 0, "out-of-range MXL draws are counted (Stats::texMipClamped)");
    if (upscale > 1)
        expectTrue(gs->stats().texUpscaled > 0, "upscaled copies built for the clamped chains");
}

static void ambientOcclusionTest(Config cfg) {
    cfg.scale = 1;
    for (const auto mode : {AmbientOcclusion::Off, AmbientOcclusion::Ssao, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        auto plane = [&](int left, int right, uint32_t z) {
            world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
            for (unsigned i = 0; i < 4; ++i) {
                world.qw(180 | (180ull << 32), 180 | (128ull << 32));
                world.qw(xy(i & 1 ? right : left, i & 2 ? 512 : 0), z);
            }
        };
        plane(0, 256, 34359738);
        plane(256, 512, 37145663);
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);

        Gif hud;
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 238, 290, 255, 307, 240, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "ambient occlusion readback");
            continue;
        }
        expectPixel(image, 80, 248, 180, 180, 180, 1, "open surface keeps its colour");
        expectPixel(image, 247, 298, 240, 40, 50, 1, "post-world HUD keeps its colour");
        const uint8_t contact = image.rgba[(248 * image.width + 248) * 4];
        expectTrue(mode == AmbientOcclusion::Off ? contact == 180 : contact < 175 && contact > 100,
                   "ambient occlusion darkens the depth step");
    }
}

static void ambientOcclusionGrazingTest(Config cfg) {
    cfg.scale = 3;
    for (const auto mode : {AmbientOcclusion::Ssao, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "grazing ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 8388608.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        camera.viewportOffset[2] = 134217728.0f;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        auto quad = [&](int left, int right, int top, int bottom, uint32_t topZ, uint32_t bottomZ) {
            world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
            for (unsigned i = 0; i < 4; ++i) {
                world.qw(180 | (180ull << 32), 180 | (128ull << 32));
                world.qw(xy(i & 1 ? right : left, i & 2 ? bottom : top), i & 2 ? bottomZ : topZ);
            }
        };
        // On the left, the plane's slope is one quarter of a D32 float step per render pixel.
        // The quantized depths repeat across rows even though the surface is flat and slopes away.
        constexpr uint32_t farDepth = 0x80000000u;
        constexpr uint32_t topZ = farDepth + 380297u;
        quad(0, 256, 0, 512, topZ, topZ + 512 * 192u);
        // The steeper floor on the right recedes toward y = 128 and meets a wall at y = 304.
        auto floorZ = [](int y) { return farDepth + static_cast<uint32_t>(y - 128) * 4096u; };
        quad(256, 512, 132, 512, floorZ(132), floorZ(512));
        quad(256, 512, 0, 304, floorZ(304), floorZ(304));
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);

        Gif hud;
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 0, 0, 16, 16, 240, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "grazing ambient occlusion readback");
            continue;
        }
        auto red = [&](unsigned x, unsigned y) { return image.rgba[(y * image.width + x) * 4]; };
        unsigned shadedFloor = 0;
        for (unsigned y = 160 * cfg.scale; y < 490 * cfg.scale; ++y)
            for (unsigned x = 48 * cfg.scale; x < 200 * cfg.scale; ++x)
                shadedFloor += red(x, y) < 179 || red(x, y) > 181;
        expectTrue(shadedFloor == 0, "grazing floor stays evenly lit at 3x");
        const uint8_t contact = red(384 * cfg.scale, 310 * cfg.scale);
        expectTrue(contact < 175 && contact > 100, "wall-floor contact darkens at 3x");
    }
}

static void ambientOcclusionSilhouetteTest(Config cfg) {
    cfg.scale = 3;
    for (const auto mode : {AmbientOcclusion::Off, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "thin-silhouette ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        auto plane = [&](float left, float right, float top, float bottom, uint32_t z, uint64_t colour,
                         uint32_t rise = 0) {
            world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
            for (unsigned i = 0; i < 4; ++i) {
                world.qw(colour | (colour << 32), colour | (128ull << 32));
                world.qw(xy(i & 1 ? right : left, i & 2 ? bottom : top), z + (i & 1 ? rise : 0));
            }
        };
        // Two physical foreground pixels. The middle has farther geometry on both sides;
        // the upper and lower sections border a gap on opposite sides.
        plane(255.75f, 512, 0, 192, 52861136, 120);
        plane(0, 512, 192, 320, 52861136, 120);
        plane(0, 255.125f, 320, 512, 52861136, 120);
        plane(255.125f, 255.75f, 32, 480, 57266231, 180);
        // An intact sloping plane bordering the same gap still has a valid inward fit.
        plane(40, 140, 24, 176, 57266231, 150, 20000000);
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);
        Gif hud;
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 44, 48, 49, 54, 220, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "thin-silhouette ambient occlusion readback");
            continue;
        }
        expectPixel(image, 765, 768, 180, 180, 180, 1, "near silhouette does not shade itself (left edge)");
        expectPixel(image, 766, 768, 180, 180, 180, 1, "near silhouette does not shade itself (right edge)");
        expectPixel(image, 765, 300, 180, 180, 180, 1, "near silhouette stays lit with a gap on the left");
        expectPixel(image, 766, 300, 180, 180, 180, 1, "near silhouette stays lit next to farther right geometry");
        expectPixel(image, 765, 1230, 180, 180, 180, 1, "near silhouette stays lit next to farther left geometry");
        expectPixel(image, 766, 1230, 180, 180, 180, 1, "near silhouette stays lit with a gap on the right");
        expectPixel(image, 120, 300, 150, 150, 150, 1, "edge of a sloping plane uses its valid inward fit");
        expectPixel(image, 450, 768, 120, 120, 120, 1, "far open plane keeps its colour");
    }
}

// Issue #46: a figure standing well in front of a wall must not print a dark halo of its silhouette onto the wall.
// The gap (600 units) is beyond the sampling kernel's world radius at the wall (216 px * 2400 / 1200 px = 432 units)
// but inside the old fixed 900-unit falloff, which let samples landing on the figure occlude the wall.
static void ambientOcclusionHaloTest(Config cfg) {
    cfg.scale = 3;
    for (const auto mode : {AmbientOcclusion::Ssao, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "silhouette halo ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        auto plane = [&](int left, int right, int top, int bottom, uint32_t z, uint64_t colour) {
            world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
            for (unsigned i = 0; i < 4; ++i) {
                world.qw(colour | (colour << 32), colour | (128ull << 32));
                world.qw(xy(i & 1 ? right : left, i & 2 ? bottom : top), z);
            }
        };
        // Far wall at view depth 2400, a figure-sized panel at depth 1800 in front of it (z = 2^32 * 32 / depth).
        plane(0, 512, 0, 512, 57266231, 180);
        plane(200, 300, 96, 416, 76354975, 120);
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);
        Gif hud; // the world pass, and its occlusion, completes when post-world drawing starts
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 0, 0, 8, 8, 240, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "silhouette halo ambient occlusion readback");
            continue;
        }
        expectPixel(image, 906, 768, 180, 180, 180, 1, "far wall right beside the silhouette has no halo");
        expectPixel(image, 960, 768, 180, 180, 180, 1, "far wall near the silhouette has no halo");
        expectPixel(image, 580, 768, 180, 180, 180, 1, "far wall left of the silhouette has no halo");
        expectPixel(image, 750, 270, 180, 180, 180, 1, "far wall above the silhouette has no halo");
        expectPixel(image, 750, 768, 120, 120, 120, 1, "near silhouette stays lit");
    }
}

// Issue #55: the folds between large terrain triangles far below a flying camera must not be outlined. Two triangles
// meet along the quad's diagonal, farthest from the camera there (view depth 30000), with a 23 degree bend.
static void ambientOcclusionFoldTest(Config cfg) {
    cfg.scale = 3;
    for (const auto mode : {AmbientOcclusion::Ssao, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "terrain fold ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        // Reciprocal depth rises by 0.2 / focal length per pixel away from the fold on both sides.
        constexpr uint32_t fold = 4581298, corner = 5410513;
        world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
        for (unsigned i = 0; i < 4; ++i) {
            world.qw(180 | (180ull << 32), 180 | (128ull << 32));
            world.qw(xy(i & 1 ? 512 : 0, i & 2 ? 512 : 0), i == 1 || i == 2 ? fold : corner);
        }
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);
        Gif hud;
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 0, 0, 8, 8, 240, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "terrain fold ambient occlusion readback");
            continue;
        }
        unsigned shaded = 0, darkest = 255;
        for (unsigned y = 16 * cfg.scale; y < 496 * cfg.scale; ++y)
            for (unsigned x = 16 * cfg.scale; x < 496 * cfg.scale; ++x) {
                const unsigned red = image.rgba[(y * image.width + x) * 4];
                shaded += red < 179;
                darkest = std::min(darkest, red);
            }
        std::printf("terrain fold: %u shaded pixels, darkest %u of 180\n", shaded, darkest);
        expectTrue(shaded == 0, "a distant fold between terrain triangles is not outlined");
    }
}
// Issues #46 and #55: the shade a figure casts on a wall close behind it must fade out evenly. Every pixel used to take
// its samples at the same few offsets, which stamped the figure's edge onto the wall once per sample: parallel stripes
// hanging in the air beside it. Along a row and a column away from the panel no pixel may differ from the next by more
// than a small step, and the shade must not grow again.
static void ambientOcclusionStripeTest(Config cfg) {
    cfg.scale = 3;
    for (const auto mode : {AmbientOcclusion::Ssao, AmbientOcclusion::Hbao}) {
        cfg.ambientOcclusion = mode;
        auto gs = Renderer::create(cfg);
        expectTrue(gs != nullptr, "stripe ambient occlusion renderer");
        if (!gs)
            return;
        SceneGuideCamera camera{};
        camera.flags = SceneGuideCamera::Valid | SceneGuideCamera::World | SceneGuideCamera::HaveViewport |
                       SceneGuideCamera::InfiniteFar;
        camera.frameWidth = camera.frameHeight = 512;
        camera.projectionScale[0] = camera.projectionScale[1] = 1;
        camera.viewportScale[0] = camera.viewportScale[1] = 400.0f;
        camera.viewportScale[2] = 268435456.0f;
        camera.viewportOffset[0] = camera.viewportOffset[1] = 2048 + 256;
        gs->noteSceneCamera(camera);

        Gif world;
        world.ad({{FRAME_1, 8ull << 16},
                  {ZBUF_1, 140ull},
                  {XYOFFSET_1, kOfs},
                  {SCISSOR_1, 511ull << 16 | 511ull << 48},
                  {PRMODECONT, 1},
                  {COLCLAMP, 1},
                  {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 2)}});
        auto plane = [&](int left, int right, int top, int bottom, uint32_t z, uint64_t colour) {
            world.tag(4, true, true, mkPrim(4, 0, 0, 0, 0, 0), 0, 2, 0x51);
            for (unsigned i = 0; i < 4; ++i) {
                world.qw(colour | (colour << 32), colour | (128ull << 32));
                world.qw(xy(i & 1 ? right : left, i & 2 ? bottom : top), z);
            }
        };
        // Wall at view depth 1200, a panel 60 units in front of it (z = 2^32 * 32 / depth).
        plane(0, 512, 0, 512, 114532461, 240);
        plane(200, 300, 96, 416, 120560485, 120);
        gs->submitGifPacket(GifPath::Path3, world.d.data(), static_cast<uint32_t>(world.d.size()));
        camera = {};
        camera.flags = SceneGuideCamera::EndWorld;
        gs->noteSceneCamera(camera);
        Gif hud;
        hud.ad({{ZBUF_1, 140ull | (1ull << 32)}, {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 0, 1)}});
        sprite(hud, 0, 0, 8, 8, 240, 40, 50, 128, 0, static_cast<int>(mkPrim(6, 0, 0, 0, 0, 0)));
        gs->submitGifPacket(GifPath::Path3, hud.d.data(), static_cast<uint32_t>(hud.d.size()));
        Image image;
        if (!gs->captureFramebuffer(0, 8, 0, 512, 512, image)) {
            expectTrue(false, "stripe ambient occlusion readback");
            continue;
        }
        for (const bool row : {true, false}) {
            int step = 0, regrowth = 0, brightest = 0, first = 0;
            for (int i = 0; i < 270; ++i) {
                const int x = row ? 904 + i : 750, y = row ? 768 : 284 - i;
                const int red = image.rgba[(static_cast<size_t>(y) * image.width + x) * 4];
                if (i == 0)
                    first = brightest = red;
                else {
                    const int before =
                        image.rgba[(static_cast<size_t>(row ? y : y + 1) * image.width + (row ? x - 1 : x)) * 4];
                    step = std::max(step, std::abs(red - before));
                }
                brightest = std::max(brightest, red);
                regrowth = std::max(regrowth, brightest - red);
            }
            std::printf("figure before a wall, %s, %s: %d at the edge, largest step %d, regrowth %d\n",
                        mode == AmbientOcclusion::Ssao ? "SSAO" : "HBAO", row ? "row" : "column", first, step,
                        regrowth);
            expectTrue(first < 235, "a figure close to a wall shades it");
            expectTrue(brightest == 240, "the shade ends");
            // 13 to 22 with fixed sample offsets
            expectTrue(step <= 6 && regrowth <= 2, "the shade beside a figure has no stripes");
        }
    }
}
int main(int argc, char** argv) {
    // --device-loss-only [--device-loss-site <site>]: the forced-loss case alone (deviceLossTest). The switches are
    // set before the first renderer reads them.
    const char* lossSite = "frame";
    bool lossOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--device-loss-only"))
            lossOnly = true;
        else if (!std::strcmp(argv[i], "--device-loss-site") && i + 1 < argc)
            lossSite = argv[++i];
    }
    if (lossOnly) {
#if defined(_WIN32)
        _putenv_s("GSR_TEST_DEVICE_LOSS", "1");
        _putenv_s("GSR_TEST_DEVICE_LOSS_SITE", lossSite);
#else
        setenv("GSR_TEST_DEVICE_LOSS", "1", 1);
        setenv("GSR_TEST_DEVICE_LOSS_SITE", lossSite, 1);
#endif
    }
    Config cfg;
    bool alphaOnly = false, rtFilterOnly = false, inventoryAlphaOnly = false, rtShiftedRowOnly = false,
         rtCacheCoherenceOnly = false;
    std::string outDir = GSR_OUT_DIR;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warp"))
            cfg.forceWarp = true;
        else if (!std::strcmp(argv[i], "--alpha-only"))
            alphaOnly = true;
        else if (!std::strcmp(argv[i], "--rt-filter-only"))
            rtFilterOnly = true;
        else if (!std::strcmp(argv[i], "--inventory-alpha-only"))
            inventoryAlphaOnly = true;
        else if (!std::strcmp(argv[i], "--rt-shifted-row-only"))
            rtShiftedRowOnly = true;
        else if (!std::strcmp(argv[i], "--rt-cache-coherence-only"))
            rtCacheCoherenceOnly = true;
        else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc)
            cfg.scale = (uint32_t)std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc)
            outDir = argv[++i];
        else if (!std::strcmp(argv[i], "--log"))
            cfg.logUnsupported = true;
        else if (!std::strcmp(argv[i], "--gpu-api") && i + 1 < argc) // WebGPU build: vulkan | d3d12 | opengl
            cfg.gpuApi = parseRendererChoice(argv[++i]).gpuApi;
    }
    cfg.vsync = false;
#if defined(GSR_PARTIAL_UPLOAD_ONLY)
#if defined(GSR_TEST_WEBGPU)
    // Like the full suite below, this subset needs a hardware adapter: the software one (WARP, the only adapter of a
    // CI machine) rounds blends differently from the mirror. Without one, report it and pass.
    if (!cfg.forceWarp) {
        cfg.allowWarp = false;
        if (!Renderer::create(cfg)) {
            std::printf("SKIP: no hardware WebGPU adapter\n");
            return 0;
        }
    }
#endif
    solidMirrorTest(cfg);
    partialUploadTest(cfg);
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
#endif
#if defined(GSR_TEST_WEBGPU)
    if (!cfg.forceWarp) {
        cfg.allowWarp = false;
        const auto probe = Renderer::create(cfg);
        if (!probe) {
            std::printf("SKIP: no hardware WebGPU adapter (--warp runs on the software one)\n");
            return 77;
        }
        // A named API falls back to the automatic one when it cannot start: that is not the run that was asked for.
        const std::string adapter = probe->adapterName();
        std::printf("adapter: %s\n", adapter.c_str());
        if (cfg.gpuApi != Config::GpuApi::Auto &&
            adapter.find(std::string("(") + gpuApiName(cfg.gpuApi) + ")") == std::string::npos) {
            std::printf("SKIP: the renderer is not on %s\n", gpuApiName(cfg.gpuApi));
            return 77;
        }
    }
#endif
    if (lossOnly) { // small and independent of the adapter's rounding: the same case on a software adapter (CI)
        deviceLossTest(cfg, lossSite);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--sky-ramp-only")) {
            skyRampFilterTest(cfg);
            return g_fail ? 1 : 0;
        } else if (!std::strcmp(argv[i], "--projected-shadow-only")) {
            projectedShadowTest(cfg);
            return g_fail ? 1 : 0;
        } else if (!std::strcmp(argv[i], "--ambient-occlusion-only")) {
            ambientOcclusionTest(cfg);
            ambientOcclusionGrazingTest(cfg);
            ambientOcclusionSilhouetteTest(cfg);
            ambientOcclusionHaloTest(cfg);
            ambientOcclusionFoldTest(cfg);
            ambientOcclusionStripeTest(cfg);
            return g_fail ? 1 : 0;
        }
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--save-preview-only")) {
            std::filesystem::create_directories(outDir);
            savePreviewTest(cfg, outDir);
            std::printf("%d checks, %d failed\n", g_checks, g_fail);
            return g_fail ? 1 : 0;
        }
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--inventory-textures-only")) {
            streamedReplacementTest(cfg, outDir);
            guiPagePackFirstFrameTest(cfg, outDir);
            menuPictureTest(cfg, outDir);
            aliasedPackTest(cfg, outDir);
            inventoryFontShadowTest(cfg);
            runtimeAtlasTest(cfg);
            std::printf("%d checks, %d failed\n", g_checks, g_fail);
            return g_fail ? 1 : 0;
        }
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--mip-chain-only")) {
            mipChainLimitTest(cfg, 1);
            mipChainLimitTest(cfg, 4);
            std::printf("%d checks, %d failed\n", g_checks, g_fail);
            return g_fail ? 1 : 0;
        }
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--loading-only")) {
            runtimeAtlasTest(cfg);
            loadingCanvasTest(cfg);
            std::printf("%d checks, %d failed\n", g_checks, g_fail);
            return g_fail ? 1 : 0;
        }
    if (alphaOnly) {
        alphaPipelineTest(cfg);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (rtFilterOnly) {
        rtFilterDiagnostic(cfg);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (inventoryAlphaOnly) {
        inventoryAlphaMaskTest(cfg);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (rtShiftedRowOnly) {
        rtShiftedRowTest(cfg);
        rtOverlapTest(cfg);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (rtCacheCoherenceOnly) {
        rtCacheCoherenceDiagnostic(cfg);
        std::printf("%d checks, %d failed\n", g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    auto gs = Renderer::create(cfg);
    if (!gs) {
        std::printf("renderer creation failed\n");
        return 2;
    }
    std::printf("adapter: %s  scale %u\n", gs->adapterName().c_str(), cfg.scale);

    const uint32_t FBW = 10, ZBP = 140, CBP = 0x2600, TBP = 0x2700;
    Gif g;
    // --- setup
    g.ad({{FRAME_1, 0ull | ((uint64_t)FBW << 16) | (0ull << 24)},
          {ZBUF_1, (uint64_t)ZBP | (0ull << 24)},
          {XYOFFSET_1, kOfs},
          {SCISSOR_1, 0ull | (639ull << 16) | (0ull << 32) | (447ull << 48)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)},
          {COLCLAMP, 1},
          {PRMODECONT, 1},
          {TEXA, 0x80 | (0x80ull << 32)}});
    // clear (sprite, flat colour) with z = 0
    g.ad({{PRIM, mkPrim(6, 0, 0, 0, 0, 0)}});
    g.tag(2, true, false, 0, 0, 2, 0x51);
    g.qw(32 | (32ull << 32), 64 | (0x80ull << 32));
    g.qw(xy(0, 0), 0);
    g.qw(32 | (32ull << 32), 64 | (0x80ull << 32));
    g.qw(xy(640, 448), 0);

    // --- CLUT (256 x CT32, hardware index quirk: u[swap34(j)] = pal[j]) and an 8-bit texture
    {
        uint32_t pal[256];
        for (int i = 0; i < 256; ++i) {
            const uint32_t r = i, gg = 255 - i, b = (i * 3) & 255, a = (i == 0) ? 0 : 0x80;
            pal[i] = r | (gg << 8) | (b << 16) | (a << 24);
        }
        uint32_t up[256];
        for (int j = 0; j < 256; ++j)
            up[swap34(j)] = pal[j];
        std::vector<uint8_t> bytes(1024);
        std::memcpy(bytes.data(), up, 1024);
        uploadImage(g, CBP, 1, 0, 0, 0, 16, 16, bytes);

        std::vector<uint8_t> tex(64 * 64);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                tex[y * 64 + x] = (((x >> 3) ^ (y >> 3)) & 1) ? 0 : (uint8_t)(((x * 2 + y * 2) & 255) | 1);
        uploadImage(g, TBP, 1, 0x13, 0, 0, 64, 64, tex);
    }

    // --- perspective-correct textured tristrip (T8 + CLUT, bilinear)
    g.ad({{TEX0_1, mkTex0(TBP, 1, 0x13, 6, 6, 1, 0, CBP, 0, 0, 0, 1)},
          {TEX1_1, (1ull << 5) | (1ull << 6)},
          {CLAMP_1, 0},
          {TEST_1, mkTest(1, 6, 0x20, 0, 0, 0, 1, 2)}, // alpha test GREATER 0x20 (kills transparent texels), z GEQUAL
          {PRIM, mkPrim(4, 1, 1, 0, 0, 0)}});
    {
        const float qt = 0.4167f;
        struct V {
            float s, t, q, x, y;
        };
        const V v[4] = {{0, 0, qt, 130, 260}, {1 * qt, 0, qt, 230, 260}, {0, 1, 1, 60, 420}, {1, 1, 1, 300, 420}};
        g.tag(4, true, false, 0, 0, 3, 0x512);
        for (auto& p : v) {
            g.qw(fbits(p.s * (p.q == 1 ? 1 : 1)) | (fbits(p.t * p.q) << 32), fbits(p.q));
            g.qw(0x80 | (0x80ull << 32), 0x80 | (0x80ull << 32));
            g.qw(xy(p.x, p.y), 0x100000);
        }
    }

    // --- DECAL point-sampled sprite with FST uv
    g.ad({{TEX0_1, mkTex0(TBP, 1, 0x13, 6, 6, 1, 1, CBP, 0, 0, 0, 0)}, {TEX1_1, 0}});
    sprite(g, 340, 40, 580, 200, 0x80, 0x80, 0x80, 0x80, 0x200000, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 64, 64);

    // --- alpha blended sprite and additive sprite
    g.ad({{TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)}, {ALPHA_1, mkAlpha(0, 1, 0, 1, 0)}});
    sprite(g, 200, 300, 360, 420, 255, 0, 0, 0x40, 0x300000, (int)mkPrim(6, 0, 0, 0, 1, 0));
    g.ad({{ALPHA_1, mkAlpha(0, 2, 0, 1, 0)}});
    sprite(g, 250, 330, 450, 430, 0, 200, 0, 0x60, 0x310000, (int)mkPrim(6, 0, 0, 0, 1, 0));
    // subtractive: Cd - Cs*As
    g.ad({{ALPHA_1, mkAlpha(2, 0, 0, 1, 0)}});
    sprite(g, 470, 350, 600, 430, 100, 100, 100, 0x80, 0x320000, (int)mkPrim(6, 0, 0, 0, 1, 0));
    // shader-path blend (Cd as A: (Cd - Cs)*FIX + Cs) with FIX 0x40
    g.ad({{ALPHA_1, mkAlpha(1, 0, 2, 0, 0x40)}});
    sprite(g, 480, 220, 600, 260, 255, 255, 0, 0x80, 0x330000, (int)mkPrim(6, 0, 0, 0, 1, 0));

    // --- fog: gouraud triangle
    g.ad({{FOGCOL, 255 | (255ull << 8) | (0ull << 16)}, {PRIM, mkPrim(3, 1, 0, 1, 0, 0)}});
    g.tag(3, true, false, 0, 0, 3, 0x5A1);
    {
        struct V {
            uint8_t r, g, b, f;
            float x, y;
        };
        const V v[3] = {{255, 0, 0, 255, 470, 260}, {0, 255, 0, 0, 630, 260}, {0, 0, 255, 128, 550, 340}};
        for (auto& p : v) {
            g.qw(p.r | ((uint64_t)p.g << 32), p.b | (0x80ull << 32));
            g.qw(0, (uint64_t)p.f << 36); // FOG packed: F at bits 100..107
            g.qw(xy(p.x, p.y), 0x340000);
        }
    }

    // --- framebuffer as a texture (feedback): shrink the screen into the top-left corner
    g.ad({{TEX0_1, mkTex0(0, FBW, 0, 10, 9, 0, 1, 0, 0, 0, 0, 0)},
          {TEX1_1, (1ull << 5) | (1ull << 6)},
          {TEST_1, mkTest(0, 1, 0, 0, 0, 0, 1, 1)}});
    sprite(g, 8, 8, 168, 120, 0x80, 0x80, 0x80, 0x80, 0x400000, (int)mkPrim(6, 0, 1, 0, 0, 1), 0, 0, 640, 448);

    // --- transfers: host->local, local->local, local->host round trip
    {
        std::vector<uint8_t> pat(32 * 16 * 4);
        for (size_t i = 0; i < pat.size(); ++i)
            pat[i] = (uint8_t)(i * 7 + 3);
        uploadImage(g, 0x3000, 1, 0, 3, 5, 32, 16, pat);
        g.ad({{BITBLTBUF, (0x3000ull) | (1ull << 16) | (0ull << 24) | (0x3200ull << 32) | (1ull << 48) | (0ull << 56)},
              {TRXPOS, (3ull) | (5ull << 16) | (10ull << 32) | (2ull << 48)},
              {TRXREG, 32ull | (16ull << 32)},
              {TRXDIR, 2}});
        g.ad({{BITBLTBUF, (0x3200ull) | (1ull << 16)},
              {TRXPOS, (10ull) | (2ull << 16)},
              {TRXREG, 32ull | (16ull << 32)},
              {TRXDIR, 1}});
        gs->submitGifPacket(GifPath::Path3, g.d.data(), (uint32_t)g.d.size());
        std::vector<uint8_t> back(pat.size() + 64);
        const uint32_t n = gs->consumeLocalToHostBytes(back.data(), (uint32_t)back.size());
        expectTrue(n == pat.size() && std::memcmp(back.data(), pat.data(), pat.size()) == 0,
                   "host->local->local->host transfer round trip");
    }

    // --- display
    gs->writePriv(0x12000000, 1);                                          // PMODE EN1
    gs->writePriv(0x12000070, 0ull | ((uint64_t)FBW << 9) | (0ull << 15)); // DISPFB1
    gs->writePriv(0x12000080, 0ull | (639ull * 4 + 3) << 32 | (447ull << 44) | (3ull << 23));
    gs->vsync(true);

    Image img;
    if (!gs->captureDisplay(img)) {
        std::printf("capture failed\n");
        return 2;
    }
    const uint32_t S = cfg.scale;
    auto px = [&](int x, int y) { return std::pair<int, int>(x * S + S / 2, y * S + S / 2); };
    auto E = [&](int x, int y, int r, int gg, int b, int tol, const char* what) {
        auto p = px(x, y);
        expectPixel(img, p.first, p.second, r, gg, b, tol, what);
    };
    E(620, 20, 32, 32, 64, 1, "clear colour");
    E(340, 310, 143, 16, 32, 3, "alpha blend (red a=0x40)");
    E(400, 380, 32, 182, 64, 3, "additive blend (green a=0x60)");
    E(540, 400, 0, 0, 0, 3, "subtractive blend clamps to 0");
    E(540, 240, 255 * 1 / 1, 255 - 0, 0, 255, "shader blend (just must not crash)");
    E(620, 263, 245, 247, 0, 30, "fog towards FOGCOL");
    std::printf("  stats: draws %llu, tris %llu, tex decodes %llu, cache hits %llu, rt samples %llu, readbacks %llu, "
                "hwblend %llu, sbblend %llu\n",
                (unsigned long long)gs->stats().drawCalls, (unsigned long long)gs->stats().triangles,
                (unsigned long long)gs->stats().textureDecodes, (unsigned long long)gs->stats().textureCacheHits,
                (unsigned long long)gs->stats().rtSamples, (unsigned long long)gs->stats().rtReadbacks,
                (unsigned long long)gs->stats().hwBlendDraws, (unsigned long long)gs->stats().shaderBlendDraws);

    const std::string base = outDir + "\\synthetic_scene1";
    writePng((base + ".png").c_str(), img);
    writeBmp((base + ".bmp").c_str(), img);
    std::printf("wrote %s.png\n", base.c_str());

    // --- GS memory coherence: force the GPU render target back into local memory and read a pixel
    gs->flushToMemory();
    const uint32_t mem00 = gs->readVram(0, 0, FBW, 620, 20);
    expectTrue((mem00 & 0xFFFFFF) == (32u | (32u << 8) | (64u << 16)),
               "render target read back into local memory (CT32 swizzle)");

    seamTest(cfg, true, outDir);
    seamTest(cfg, false, outDir);
    wrappedTriangleTest(cfg);
    fadeTest(cfg, outDir);
    texFormatTests(cfg);
    runtimeAtlasTest(cfg);
    streamedReplacementTest(cfg, outDir);
    guiPagePackFirstFrameTest(cfg, outDir);
    menuPictureTest(cfg, outDir);
    aliasedPackTest(cfg, outDir);
    savePreviewTest(cfg, outDir);
    inventoryFontShadowTest(cfg);
    rtAlphaTest(cfg);
    alphaPipelineTest(cfg);
    inventoryAlphaMaskTest(cfg);
    rtShiftedRowTest(cfg);
    rtCacheCoherenceDiagnostic(cfg);
    uploadCoherenceTest(cfg);
    uploadReadSkipTest(cfg);
    partialUploadTest(cfg);
    localCopyTest(cfg);
    rtOverlapTest(cfg);
    staleTargetTextureTest(cfg);
    lazyTargetRowsTest(cfg);
    lastPageMirrorTest(cfg);
    targetReplicationTest(cfg);
    motionBatchTest(cfg);
    hudClusterTest(cfg);
    hudAtlasBilinearTest(cfg);
    skyRampFilterTest(cfg);
    projectedShadowTest(cfg);
    loadingCanvasTest(cfg);
    ambientOcclusionTest(cfg);
    ambientOcclusionGrazingTest(cfg);
    ambientOcclusionSilhouetteTest(cfg);
    ambientOcclusionHaloTest(cfg);
    ambientOcclusionFoldTest(cfg);
    ambientOcclusionStripeTest(cfg);
    mipChainLimitTest(cfg, 1);
    mipChainLimitTest(cfg, 4);

    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
