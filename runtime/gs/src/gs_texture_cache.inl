// Texture cache: decode, HD texture pack, background upscaling and replacement. Shared by the hardware backends
// (gs_backend_shared.h): compiled once per backend with GSR_IMPL naming its Impl, after the backend's private header.
//
// Backend interface (members of GSR_IMPL):
//   GpuTexture (type)        handle of a sampled texture
//   createSampledTexture     a sampled RGBA8 texture from CPU levels; called on a worker when kCaps.texturesOffThread
//   copyAliasedBlocks        copy the blocks a render target owns from its GPU image into a texture
//   kCaps.materialDetail     createMaterialTexture, noteMaterialTexture and the material table (material_detail.h)
// Everything else used here (targets, flushes, the worker pool) is shared state or another shared unit.
#include "gsr/usable_cpus.h"

#ifndef GSR_IMPL
#error "define GSR_IMPL (the backend's Impl) and include the backend's private header first"
#endif

namespace gsr {

bool GSR_IMPL::iequals(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (std::tolower((unsigned char)*a) != std::tolower((unsigned char)*b))
            return false;
    return *a == *b;
}

void GSR_IMPL::initTexQuality() {
    if constexpr (kCaps.terrainDetail)
        initTerrain();
    if constexpr (kCaps.materialDetail)
        initMaterial();
    upFactorCfg = cfg.textureUpscale;
    upAlgoCfg = (texup::Algo)std::min(cfg.textureUpscaleFilter, 2u);
    aniso = cfg.anisotropic;
    userMipBias = cfg.mipBias;
    mipBias = cfg.mipBiasAuto ? -std::log2((float)scale) : cfg.mipBias;
    texDump = cfg.textureDump;
    texReplace = cfg.textureReplace;
    hudScale = cfg.hudScaleX > 0.2f && cfg.hudScaleX <= 1.0f ? cfg.hudScaleX : 1.0f;
    smoothHL = cfg.smoothMenuHighlight;
    if (runtimeFlags().hudScale)
        hudScale = *runtimeFlags().hudScale;
    if (runtimeFlags().smoothHighlight)
        smoothHL = *runtimeFlags().smoothHighlight;
    texDir = cfg.textureDir.empty() ? "textures" : cfg.textureDir;
    upSync = cfg.textureUpscaleSync;
    texBudget = (uint64_t)std::max(64u, cfg.textureBudgetMB ? cfg.textureBudgetMB : 1536u) << 20;
    texBudgetAuto = cfg.textureBudgetMB == 0; // 0 = 40 % of the dedicated VRAM (set when the adapter is known)
    const RuntimeFlags& f = runtimeFlags();
    if (f.texUpFactor)
        upFactorCfg = *f.texUpFactor;
    if (f.texUpFilter)
        upAlgoCfg = (texup::Algo)*f.texUpFilter;
    if (f.aniso)
        aniso = *f.aniso;
    if (f.hwFilter)
        cfg.hardwareTextureFilter = *f.hwFilter;
    if (f.mipBias) {
        userMipBias = f.mipBias->value;
        mipBias = f.mipBias->automatic ? -std::log2((float)scale) : userMipBias;
    }
    if (f.texDump)
        texDump = *f.texDump;
    if (f.texReplace)
        texReplace = *f.texReplace;
    if (f.texDir)
        texDir = *f.texDir;
    if (f.texBudget) {
        texBudget = (uint64_t)std::max(64, *f.texBudget) << 20;
        texBudgetAuto = *f.texBudget <= 0;
    }
    hdKeepSeconds = cfg.hdTextureKeepSeconds;
    hdMips = cfg.hdTextureMips;
    if (f.texKeep)
        hdKeepSeconds = (uint32_t)std::max(0, *f.texKeep);
    if (f.hdMips)
        hdMips = *f.hdMips;
    if (hdKeepSeconds)
        hdKeepSeconds = std::clamp(hdKeepSeconds, 4u, 600u);
    if (f.texUpSync)
        upSync = *f.texUpSync;
    if (f.paletteHd)
        texPaletteHd = *f.paletteHd;
    upLog = f.texUpLog;
    upFactorCfg = normUpFactor(upFactorCfg);
    aniso = aniso > 16 ? 16 : aniso;
    scanTexDir();
    ensurePool();
    if (!cfg.menuPictureFile.empty()) {
        menuPictures = std::make_shared<MenuPictures>();
        menuList = menuPictures->open(cfg.menuPictureFile);
    }
}

uint32_t GSR_IMPL::normUpFactor(uint32_t f) {
    if (f != 0 && f != 1 && f != 2 && f != 4 && f != 8)
        f = f > 8 ? 8 : (f >= 3 ? 4 : 1);
    return f;
}

void GSR_IMPL::ensurePool() {
    const bool anyJob = upFactorCfg != 1 || texDump || (texReplace && !replIndex.empty());
    if (anyJob && !upSync && !pool) {
        const unsigned hc = std::max(2u, gsr::usableCpus());
        pool = std::make_unique<texup::Pool>(std::clamp(hc / 2, 1u, 4u));
    }
}

// (re)read the replacement index / exclude list / already dumped hashes from texDir
void GSR_IMPL::scanTexDir() {
    replIndex.clear();
    aliasIndex.clear();
    excluded.clear();
    dumped.clear();
    dumpDir = texDir + "/dump";
    if (texReplace || texDump) {
        for (const std::string& f : texup::listDir(texDir)) {
            if (f.size() < 20)
                continue;
            const std::string ext = f.substr(f.size() - 4);
            if (!iequals(ext.c_str(), ".png") && !iequals(ext.c_str(), ".dds"))
                continue;
            char* end = nullptr;
            const std::string head = f.substr(0, 16);
            const uint64_t h = std::strtoull(head.c_str(), &end, 16);
            if (end == head.c_str() + 16)
                replIndex[h] = texDir + "/" + f;
        }
        if (FILE* af = std::fopen((texDir + "/alias.txt").c_str(), "r")) {
            char line[256];
            while (std::fgets(line, sizeof(line), af))
                if (line[0] != '#' && std::strlen(line) >= 33)
                    aliasIndex[std::strtoull(line, nullptr, 16)] = std::strtoull(line + 17, nullptr, 16);
            std::fclose(af);
        }
        if (FILE* ef = std::fopen((texDir + "/exclude.txt").c_str(), "r")) {
            char line[256];
            while (std::fgets(line, sizeof(line), ef))
                if (line[0] != '#' && std::strlen(line) >= 16)
                    excluded.insert(std::strtoull(line, nullptr, 16));
            std::fclose(ef);
        }
#if defined(__ANDROID__)
        if (texReplace && !replIndex.empty())
            std::fprintf(stderr, "[gsr] Indexed %zu HD textures in %s\n", replIndex.size(), texDir.c_str());
#endif
    }
    if constexpr (kCaps.materialDetail)
        scanMaterials();
    if (texDump) {
        texup::makeDirs(dumpDir);
        for (const std::string& f : texup::listDir(dumpDir))
            if (f.size() >= 20)
                dumped.insert(std::strtoull(f.substr(0, 16).c_str(), nullptr, 16));
    }
}

// auto: scale 1 -> off, 2-3 -> 4x, 4+ -> 8x (UI sprites: always the largest factor, they are tiny); every factor is
// capped by the texture budget (one texture with its mips may use at most 1/24 of it) and 4096 px
uint32_t GSR_IMPL::pickFactor(uint32_t W, uint32_t H, bool ui) const {
    uint32_t n = upFactorCfg;
    if (n == 0)
        n = scale >= 4 ? 8u : (scale >= 2 ? 4u : 1u);
    if (n > 1 && ui && upFactorCfg == 0)
        n = 8;
    while (n > 1 && (W * n > 4096 || H * n > 4096 || (uint64_t)W * n * H * n * 5 / 3 > texBudget / 24))
        n >>= 1;
    return n;
}

void GSR_IMPL::submitJob(std::function<void()> job, bool urgent) {
    if (pool)
        pool->submit(std::move(job), urgent);
    else
        job();
}

// The GPU texture of a finished job, from its levels (which are released).
void GSR_IMPL::createUpTexture(UpDone& d) {
    if (!d.levels.empty() && d.w) {
        std::vector<uint32_t> lw, lh;
        uint32_t w = d.w, h = d.h;
        for (size_t l = 0; l < d.levels.size(); ++l) {
            lw.push_back(w);
            lh.push_back(h);
            d.bytes += (uint64_t)w * h * 4;
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);
        }
        d.tex =
            createSampledTexture(d.levels.data(), lw.data(), lh.data(), (uint32_t)d.levels.size(), false, "hd texture");
        d.levels.clear();
        d.levels.shrink_to_fit();
        if constexpr (kCaps.materialDetail)
            createMaterialTexture(d);
    }
}

void GSR_IMPL::pushDone(UpDone&& d) {
    d.levelCount = (uint32_t)d.levels.size();
    if constexpr (kCaps.texturesOffThread)
        createUpTexture(d); // on the thread that finished the job
    {
        std::lock_guard<std::mutex> lk(doneMu);
        done.push_back(std::move(d));
    }
    doneCount.fetch_add(1);
}

// create the GPU texture of a finished job (render thread only)
void GSR_IMPL::pumpUp(std::chrono::microseconds budget) {
    CpuProfile::Scope profile(cpuProfile, CpuProfile::PumpUp);
    if (doneCount.load() == 0)
        return;
    std::vector<UpDone> local;
    {
        std::lock_guard<std::mutex> lk(doneMu);
        local.swap(done);
        doneCount.store(0);
    }
    const auto started = std::chrono::steady_clock::now();
    for (size_t i = 0; i < local.size(); ++i) {
        // Per-frame budget for the background drain: a burst of finished jobs (new scenery while moving) created all
        // their GPU textures in one frame. The rest stays queued for the next one; the first job always runs.
        if (budget.count() > 0 && i > 0 && std::chrono::steady_clock::now() - started > budget) {
            std::lock_guard<std::mutex> lk(doneMu);
            done.insert(done.begin(), std::make_move_iterator(local.begin() + i), std::make_move_iterator(local.end()));
            doneCount.fetch_add(static_cast<decltype(doneCount.load())>(local.size() - i));
            break;
        }
        UpDone& d = local[i];
        if (d.gen != upGen)
            continue; // started before a live settings change flushed the caches
        // A menu page builds a picture itself when the job made ahead for it has not finished: the first copy stays.
        if (const auto have = upCache.find(d.key); have != upCache.end() && have->second->tex) {
            if (upInflight.erase(d.key) && st.texUpPending)
                st.texUpPending--;
            continue;
        }
        auto ue = std::make_shared<UpEntry>();
        ue->factor = d.factor;
        ue->mxl = d.levelCount ? d.levelCount - 1 : 0u;
        ue->lastFrame = frame;
        if (d.levelCount && d.w) {
            if constexpr (!kCaps.texturesOffThread)
                createUpTexture(d);
            const uint64_t bytes = d.bytes;
            if (d.tex) {
                ue->tex = std::move(d.tex);
                ue->bytes = bytes;
                upBytes += bytes;
                if (d.material) { // the texture's material map counts against the same budget
                    ue->material = std::move(d.material);
                    ue->materialClass = d.materialClass;
                    ue->bytes += d.materialBytes;
                    upBytes += d.materialBytes;
                    if constexpr (kCaps.materialDetail)
                        noteMaterialTexture(d.materialBytes);
                }
                if (d.replaced)
                    st.texReplaced++;
                else {
                    st.texUpscaled++;
                    st.texUpscaleUs += d.us;
                    st.texUpscaleBytes += bytes;
                }
            } else {
                ue->tex.reset();
                ue->factor = 1;
            }
        } else
            ue->factor = 1;
        ue->menu = menuKeys.count(d.key) != 0;
        upCache[d.key] = ue;
        if (upInflight.erase(d.key) && st.texUpPending)
            st.texUpPending--;
    }
}

// The copy with this key belongs to a menu page: it stays in the cache (endFrame), so the page opens without a wait.
void GSR_IMPL::keepMenuPicture(const UpKey& key) {
    menuKeys.insert(key);
    if (const auto it = upCache.find(key); it != upCache.end())
        it->second->menu = true;
}

// Hands the remembered menu pictures to the worker threads, a few per frame, the newest first, up to the share of the
// budget they may keep.
void GSR_IMPL::buildMenuPictures() {
    if (!pool || upSync)
        return;
    for (unsigned n = 0; n < 8 && menuNext < menuList.size(); ++n) {
        const MenuPicture& p = menuList[menuList.size() - 1 - menuNext++];
        const uint64_t factor = std::max(pickFactor(p.w, p.h, p.ui != 0), texReplace && !replIndex.empty() ? 4u : 1u);
        menuPlanned += uint64_t(p.w) * p.h * factor * factor * 16 / 3;
        if (menuPlanned > texBudget / kMenuShare) {
            menuNext = menuList.size();
            return;
        }
        GsDrawState s{};
        s.tex0 = uint64_t(p.psm) << 20;
        s.clamp = p.clamp;
        TexEntry unused{};
        menuAhead = true;
        setupUpscale(unused, p.pixels, p.w, p.h, p.mxl, s, p.ui != 0, false, &p.hash);
        menuAhead = false;
    }
}

// Last level of an HD / upscaled copy (factor N) of a W x H texture with `mxl` game levels. hd_texture_mips: the copy
// gets log2(N) more levels, so a draw can go down to the game's last level in the copy's own texels (gs_shaders.h
// sampleTexture); a texture without game levels stays without.
uint32_t GSR_IMPL::upChainMxl(uint32_t W, uint32_t H, uint32_t mxl, uint32_t N) const {
    uint32_t shift = 0;
    while (hdMips && mxl && (2u << shift) <= N)
        ++shift;
    return upscaledMipLevelMax(W, H, mxl + shift);
}

// The LOD clamp of a draw that binds the copy `up` of a texture with `mxl` game levels.
uint32_t GSR_IMPL::upDrawMxl(uint32_t mxl, const UpEntry& up) const {
    return hdMips && up.factor > 1 && mxl ? up.mxl : std::min(mxl, up.mxl);
}

// does the texture entry have a ready upscaled version? (adopt it)
void GSR_IMPL::adoptUp(TexEntry& e) {
    if (!e.upWanted || e.up)
        return;
    auto it = upCache.find(e.upKey);
    if (it == upCache.end())
        return;
    if (it->second->tex)
        e.up = it->second;
    e.upWanted = false; // a failed job (no texture) leaves the native texture
}

void GSR_IMPL::resampleBilinear(const std::vector<uint32_t>& img, uint32_t rw, uint32_t rh, uint32_t tw, uint32_t th,
                                std::vector<uint32_t>& out) {
    out.resize((size_t)tw * th);
    for (uint32_t y = 0; y < th; ++y)
        for (uint32_t x = 0; x < tw; ++x) {
            const float fx = std::max(0.0f, ((float)x + 0.5f) * rw / tw - 0.5f),
                        fy = std::max(0.0f, ((float)y + 0.5f) * rh / th - 0.5f);
            const uint32_t x0 = std::min((uint32_t)fx, rw - 1), y0 = std::min((uint32_t)fy, rh - 1),
                           x1 = std::min(x0 + 1, rw - 1), y1 = std::min(y0 + 1, rh - 1);
            const float ax = fx - (float)x0, ay = fy - (float)y0;
            uint32_t o = 0;
            for (int c = 0; c < 4; ++c) {
                auto g = [&](uint32_t xx, uint32_t yy) {
                    return (float)((img[(size_t)yy * rw + xx] >> (8 * c)) & 255);
                };
                const float v =
                    (g(x0, y0) * (1 - ax) + g(x1, y0) * ax) * (1 - ay) + (g(x0, y1) * (1 - ax) + g(x1, y1) * ax) * ay;
                o |= (uint32_t)(v + 0.5f) << (8 * c);
            }
            out[(size_t)y * tw + x] = o;
        }
}

// Keep the pack's RGB and resample the game's alpha. Sharpen binary alpha to a roughly two-pixel ramp.
void GSR_IMPL::applyGameAlpha(std::vector<uint32_t>& hi, uint32_t tw, uint32_t th, const std::vector<uint32_t>& base,
                              uint32_t W, uint32_t H) {
    uint32_t amax = 0;
    bool binary = true;
    for (uint32_t p : base)
        amax = std::max(amax, p >> 24);
    for (uint32_t p : base) {
        const uint32_t a = p >> 24;
        if (a != 0 && a != amax) {
            binary = false;
            break;
        }
    }
    std::vector<uint32_t> al(base.size());
    for (size_t i = 0; i < base.size(); ++i) {
        const uint32_t a = base[i] >> 24;
        al[i] = a | (a << 8) | (a << 16) | (a << 24);
    }
    std::vector<uint32_t> up;
    resampleBilinear(al, W, H, tw, th, up);
    for (size_t i = 0; i < hi.size(); ++i) {
        float a = (float)(up[i] & 255);
        if (binary && amax) {
            const float t = a / (float)amax;
            a = std::clamp((t - 0.5f) * 4.0f + 0.5f, 0.0f, 1.0f) * (float)amax;
        }
        hi[i] = (hi[i] & 0x00FFFFFFu) | ((uint32_t)(a + 0.5f) << 24);
    }
}

// separable [1 2 1] / 4 binomial blur (a 2x2 box filter convolved with itself, centred), all four channels, clamped
// edges
void GSR_IMPL::smoothBinomial3(std::vector<uint32_t>& img, uint32_t w, uint32_t h) {
    std::vector<uint32_t> tmp(img.size());
    for (int pass = 0; pass < 2; ++pass) {
        const bool horiz = pass == 0;
        const std::vector<uint32_t>& src = horiz ? img : tmp;
        std::vector<uint32_t>& dst = horiz ? tmp : img;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t xm = horiz ? (x ? x - 1 : 0) : x, xp = horiz ? (x + 1 < w ? x + 1 : x) : x;
                const uint32_t ym = horiz ? y : (y ? y - 1 : 0), yp = horiz ? y : (y + 1 < h ? y + 1 : y);
                const uint32_t a = src[(size_t)ym * w + xm], b = src[(size_t)y * w + x], c = src[(size_t)yp * w + xp];
                uint32_t o = 0;
                for (int ch = 0; ch < 4; ++ch) {
                    const uint32_t v =
                        (((a >> (8 * ch)) & 255) + 2 * ((b >> (8 * ch)) & 255) + ((c >> (8 * ch)) & 255) + 2) >> 2;
                    o |= v << (8 * ch);
                }
                dst[(size_t)y * w + x] = o;
            }
    }
}

// called when a texture was freshly decoded: dump / replace / upscale
void GSR_IMPL::setupUpscale(TexEntry& e, const std::vector<uint32_t>& base, uint32_t W, uint32_t H, uint32_t mxl,
                            const GsDrawState& s, bool ui, bool volatileSlot, const uint64_t* decodedHash) {
    const bool wantDumpReplace = texDump || (texReplace && !replIndex.empty());
    const uint32_t factor = pickFactor(W, H, ui);
    const uint64_t hash = decodedHash ? *decodedHash : texup::hashContent(base.data(), W, H);
    // INTERFCE.TXD entry 128 supplies the masks that the guest tints and clips for the HUD gauges.
    // Both the mask color and its alpha contribute to the gauge fill.
    constexpr uint64_t kHudGaugeAtlasHash = 0x0aca2ff6ae460ac2ull;
    if (hash == kHudGaugeAtlasHash)
        return;
    e.menuArtwork = hud::menuArtwork(hash);
    auto generated = runtimeTexture(hash);
    const auto preview = W == 128 && H == 128 ? savePreview(hash) : SavePreview{};
    e.previewVersion = preview.version;
    e.previewHash = hash;
    uint32_t generatedFactor = generated && W && H ? generated->width / W : 0;
    if (generated && ((generatedFactor != 2 && generatedFactor != 4 && generatedFactor != 8) ||
                      generated->width != W * generatedFactor || generated->height != H * generatedFactor))
        generated.reset();
    if (menuAhead && (generated || !preview.path.empty()))
        return; // made by the program itself, not remembered
    const auto policy = texup::contentPolicy(isTextureHashExcluded(hash), excluded.count(hash) != 0);
    // An entry of the built-in list has no pixels: it needs a pack image that is used as it is.
    if (base.empty() &&
        !(texReplace && policy.externalFiles && replIndex.count(hash) && !texup::preservesGameAlpha(hash)))
        return;
    // A volatile slot is one whose content keeps changing (noteSlotAnimation below): palette or pixel animation, whose
    // frames are drawn native. Keep volatile full-color effect uploads on that path: an HD pack's orb-mask perimeter
    // is not safe to expose as artwork.
    const bool indexedOrArtwork = isIndexed((uint32_t)bitsOf(s.tex0, 20, 6)) || e.menuArtwork;
    if (volatileSlot && !generated && preview.path.empty() && !indexedOrArtwork)
        return;
    if (factor <= 1 && !wantDumpReplace && !generated && preview.path.empty())
        return;
    if (!policy.automaticScale)
        return;
    // The pack image of this texture: by its exact hash, else by the hash of its colours alone (same picture, other
    // alpha: the game edits palette alpha at load time; alias.txt maps such a hash to the pack file).
    auto rit = texReplace && policy.externalFiles ? replIndex.find(hash) : replIndex.end();
    bool viaAlias = false;
    if (texReplace && policy.externalFiles && rit == replIndex.end() && !replIndex.empty()) {
        const uint64_t rgbHash = texup::hashContentRgb(base.data(), W, H);
        const auto ai = aliasIndex.find(rgbHash);
        if (ai != aliasIndex.end()) {
            rit = replIndex.find(ai->second);
            viaAlias = rit != replIndex.end();
        }
        if (!viaAlias) {
            rit = replIndex.find(rgbHash);
            viaAlias = rit != replIndex.end();
        } // pack texture whose own alpha was 0
    }
    // Streaming also makes a slot volatile: the game's texture cache loads one ground texture after another into the
    // same slot while the camera turns (Order of the Flame terrain is paged this way), and three different textures
    // in 90 frames look like an animation. A texture with a pack image, found by its exact or its colour-only hash, is
    // a known still picture of the disc, not an animation frame: it keeps its HD copy. Before 2026-11-27 only an
    // exact match did, so ground textures whose palette alpha the game had edited flipped to the blurry native
    // texture while turning. The same goes for authored fonts and UI artwork streamed through a recycled slot.
    if (volatileSlot && !generated && preview.path.empty() && rit == replIndex.end())
        return;
    e.fontAtlas = generated && generated->fontAtlas;
    if (texDump && policy.externalFiles && !menuAhead && !dumped.count(hash)) {
        dumped.insert(hash);
        std::vector<uint32_t> copy = base;
        const std::string path = dumpDir + "/" + texup::hashName(hash) + ".png";
        st.texDumped++;
        bool allA0 = true; // constant alpha 0 (CT24 / TEXA 0): the PNG still holds the real RGB; the marker tells
                           // external tools never to premultiply it
        for (uint32_t px : copy)
            if (px >> 24) {
                allA0 = false;
                break;
            }
        submitJob([copy = std::move(copy), W, H, path, allA0] {
            texup::writePngRGBA(path, copy.data(), W, H);
            if (allA0)
                if (std::FILE* mf = std::fopen((path.substr(0, path.size() - 4) + ".a0").c_str(), "wb"))
                    std::fclose(mf);
        });
    }
    const bool wrapS = bitsOf(s.clamp, 0, 2) == 0, wrapT = bitsOf(s.clamp, 2, 2) == 0;
    UpKey key{};
    key.hash = hash;
    const bool replace = !preview.path.empty() || rit != replIndex.end();
    // An overlay's own hash is excluded; its base is the pack image of the disc texture it was generated from.
    std::string overlayPack;
    bool overlayAlias = false;
    if (generated && !generated->coverage.empty() && texReplace) {
        auto pit = replIndex.find(generated->packHash);
        if (pit == replIndex.end()) {
            const auto ai = aliasIndex.find(generated->packRgbHash);
            pit = replIndex.find(ai != aliasIndex.end() ? ai->second : generated->packRgbHash);
            overlayAlias = pit != replIndex.end();
        }
        if (pit != replIndex.end() && !excluded.count(generated->packHash))
            overlayPack = pit->second;
    }
    if (!preview.path.empty()) {
        key.hash ^= preview.version;
        viaAlias = true;
    }
    const bool useGameAlpha = viaAlias || texup::preservesGameAlpha(hash);
    texup::Algo algo = upAlgoCfg;
    if (ui)
        algo = texup::Algo::XBrz; // HUD / font / sprite textures at 1:1 texel mapping stay crisp (pixel-art scaler)
    if (isPhotographicTexture(hash))
        algo = texup::Algo::Smooth;
    if (generated) {
        key.factor = generatedFactor;
        key.packed = (mxl << 12) | (2u << 16) | (overlayPack.empty() ? 0u : (1u << 18));
    } else if (replace) {
        key.factor = 0; // resolved by the job
        key.packed = (mxl << 12) | (1u << 16) | (useGameAlpha ? (1u << 17) : 0u);
    } else {
        if (factor <= 1 || texup::looksUninitialized(base.data(), W, H, (uint32_t)bitsOf(s.tex0, 20, 6) == PSM_CT24))
            return;
        key.factor = factor;
        key.packed = (uint32_t)algo | ((wrapS ? 1u : 0u) << 8) | ((wrapT ? 1u : 0u) << 9) | (mxl << 12);
    }
    // The material map (material_detail.h) is loaded with the image it belongs to: the pack image's hash names it.
    const uint64_t materialHash = rit != replIndex.end() ? rit->first : hash;
    const material::Record* materialRecord = nullptr;
    if constexpr (kCaps.materialDetail)
        materialRecord = generated || !preview.path.empty() ? nullptr : materialFor(materialHash);
    const bool withMaterial = materialRecord != nullptr;
    const material::Record materialCopy = withMaterial ? *materialRecord : material::Record{};
    if (withMaterial)
        key.packed |= 1u << 20;
    e.upKey = key;
    e.upWanted = true;
    // Jobs of the page on screen run right here, with the pool's help (see below).
    const bool guiPage = !menuAhead && !engineWorldOpen && sceneCamera.guiScreen >= 0;
    if (menuPictures && (menuAhead || guiPage) && !generated && preview.path.empty()) {
        keepMenuPicture(key);
        MenuPicture picture{hash,         W, H, mxl, (uint32_t)bitsOf(s.tex0, 20, 6), (uint32_t)(s.clamp & 15),
                            ui ? 1u : 0u, {}};
        if (guiPage && menuPictures->note(picture)) {
            picture.pixels = base;
            submitJob([list = menuPictures, picture = std::move(picture)] { list->append(picture); });
        }
    }
    adoptUp(e);
    if (!e.upWanted || (upInflight.count(key) && !guiPage))
        return;
    if (upInflight.insert(key).second)
        st.texUpPending++;
    if (upDropped.erase(key))
        st.texUpRebuilt++;
    const std::string rpath = !preview.path.empty() ? preview.path : (replace ? rit->second : std::string());
    if (upLog && e.menuArtwork)
        std::fprintf(stderr, "[texup] menu artwork: %s\n", rpath.c_str());
    std::vector<uint32_t> copy = base;
    const uint32_t gen = upGen;
    const bool runHere = generated || guiPage;
    texup::RowSharer share;
    if (runHere && pool)
        share = [workers = pool.get()](uint32_t count, const std::function<void(uint32_t, uint32_t)>& rows) {
            workers->shareRows(count, rows);
        };
    auto job = [this, gen, key, share = std::move(share), copy = std::move(copy), W, H, mxl, factor, algo, wrapS, wrapT,
                replace, rpath, useGameAlpha, generated, generatedFactor, preview, overlayPack, overlayAlias,
                withMaterial, materialCopy, materialHash, materialDir = texDir] {
        const auto t0 = std::chrono::steady_clock::now();
        UpDone d;
        d.key = key;
        d.gen = gen;
        d.replaced = replace;
        std::vector<uint32_t> b0;
        uint32_t N = factor;
        texup::Algo used = algo;
        if (generated && !generated->coverage.empty()) {
            N = generatedFactor;
            const uint32_t tw = W * N, th = H * N;
            std::vector<uint32_t> img;
            uint32_t rw = 0, rh = 0;
            if (!overlayPack.empty() && texup::readImageFile(overlayPack, img, rw, rh) && rw && rh) {
                if (rw == tw && rh == th)
                    b0 = std::move(img);
                else
                    resampleBilinear(img, rw, rh, tw, th, b0);
                if (overlayAlias)
                    applyGameAlpha(b0, tw, th, copy, W, H);
            } else
                texup::upscale(copy.data(), W, H, N, texup::Algo::XBrz, wrapS, wrapT, b0, &share);
            for (size_t i = 0; i < b0.size(); ++i) {
                const uint32_t c = generated->coverage[i];
                if (!c)
                    continue;
                const uint32_t a = b0[i], b = generated->pixels[i];
                uint32_t o = 0;
                for (int ch = 0; ch < 32; ch += 8)
                    o |= ((((a >> ch) & 255) * (255 - c) + ((b >> ch) & 255) * c + 127) / 255) << ch;
                b0[i] = o;
            }
        } else if (generated) {
            N = generatedFactor;
            b0 = generated->pixels;
        } else if (replace) {
            std::vector<uint32_t> img;
            uint32_t rw = 0, rh = 0;
            if (texup::readImageFile(rpath, img, rw, rh) && rw && rh) {
                if (preview.flipY)
                    for (uint32_t y = 0; y < rh / 2; ++y)
                        for (uint32_t x = 0; x < rw; ++x)
                            std::swap(img[size_t(y) * rw + x], img[size_t(rh - 1 - y) * rw + x]);
                const double ratio = std::max((double)rw / W, (double)rh / H);
                N = 1;
                while (N < 8 && (double)N * 1.4142 < ratio)
                    N *= 2;
                while (N > 1 && (W * N > 8192 || H * N > 8192))
                    N >>= 1;
                const uint32_t tw = W * N, th = H * N;
                if (rw == tw && rh == th)
                    b0 = std::move(img);
                else
                    resampleBilinear(img, rw, rh, tw, th, b0);
                if (useGameAlpha)
                    applyGameAlpha(b0, tw, th, copy, W, H);
            } else {
                N = 1;
                std::fprintf(stderr, "[gsr] texture replacement '%s' could not be loaded\n", rpath.c_str());
                if (!preview.path.empty()) {
                    N = factor;
                    texup::upscale(copy.data(), W, H, N, texup::Algo::Smooth, wrapS, wrapT, b0, &share);
                }
            }
        } else {
            if (used == texup::Algo::Auto)
                used = texup::classify(texup::analyse(copy.data(), W, H));
            texup::upscale(copy.data(), W, H, N, used, wrapS, wrapT, b0, &share);
        }
        if (!b0.empty()) {
            d.factor = N;
            d.w = W * N;
            d.h = H * N;
            d.levels.push_back(std::move(b0));
            uint32_t lw = d.w, lh = d.h;
            for (uint32_t l = 1; l <= upChainMxl(W, H, mxl, N); ++l) {
                std::vector<uint32_t> nx;
                texup::downsample2x(d.levels.back().data(), lw, lh, nx);
                lw = std::max(1u, lw / 2);
                lh = std::max(1u, lh / 2);
                d.levels.push_back(std::move(nx));
            }
            if constexpr (kCaps.materialDetail)
                if (withMaterial)
                    loadMaterialLevels(d, materialDir, materialHash, materialCopy, W, H);
        }
        d.us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
                   .count();
        if (upLog)
            std::fprintf(stderr, "[texup] %s %ux%u -> x%u %s %.2f ms\n", texup::hashName(key.hash).c_str(), W, H,
                         d.factor,
                         generated ? (overlayPack.empty() ? "runtime-atlas" : "runtime-overlay+pack")
                                   : (replace ? "replace" : (used == texup::Algo::XBrz ? "xbrz" : "smooth")),
                         d.us / 1000.0);
        pushDone(std::move(d));
    };
    // Authored typography is a selected UI resource, not background image
    // enhancement. Upload it before this draw so loading never flashes the
    // native font while the worker queue catches up (including upscale=1).
    //
    // The GUI page on screen (inventory, menus, help boxes; the world behind them is not part of it) and 1:1 UI
    // sprites must not wait behind the world's background upscales: the first inventory open queued its HD images
    // behind every world texture and showed the native art for a while. Every image of the page (pack image or live
    // upscale) is built right here, so the page is HD from its first frame; the first open of a page pays that once
    // (later opens hit the cache). 1:1 UI sprites outside a page take the pool's urgent lane.
    if (runHere)
        job();
    else
        submitJob(std::move(job), ui && !menuAhead);
    if (upSync || runHere) {
        pumpUp();
        adoptUp(e);
    }
}

// Palette-only animated texture (fixed indices, cycling CLUT): draw this palette step from the HD index map of its
// index plane. Returns false when the native texture has to be used (no factor / pack image, map not built yet).
bool GSR_IMPL::setupPaletteHd(TexEntry& e, const std::vector<uint8_t>& indices, uint64_t indexHash,
                              const std::vector<uint32_t>& base, uint32_t W, uint32_t H, uint32_t mxl,
                              const GsDrawState& s, bool ui) {
    const uint64_t hash = texup::hashContent(base.data(), W, H);
    const auto policy = texup::contentPolicy(isTextureHashExcluded(hash), excluded.count(hash) != 0);
    if (!policy.automaticScale || indices.size() != base.size())
        return false;
    // An HD pack image of this palette step guides the map (exact hash first, then the RGB alias like setupUpscale).
    std::string packPath;
    if (texReplace && policy.externalFiles && !replIndex.empty()) {
        auto rit = replIndex.find(hash);
        if (rit == replIndex.end()) {
            const uint64_t rgbHash = texup::hashContentRgb(base.data(), W, H);
            const auto ai = aliasIndex.find(rgbHash);
            rit = replIndex.find(ai != aliasIndex.end() ? ai->second : rgbHash);
        }
        if (rit != replIndex.end())
            packPath = rit->second;
    }
    // Recolouring runs on the render thread for every new palette step: cap the map at 4x (512 px for 128 px).
    uint32_t factor = std::min(pickFactor(W, H, ui), 4u);
    if (!packPath.empty())
        factor = std::max(factor, std::min(4u, 4096u / std::max(W, H)));
    if (factor <= 1)
        return false;

    std::shared_ptr<PalettePlane>& plane = palettePlanes[indexHash];
    if (!plane || (!plane->fromPack && !packPath.empty() && plane->ready.load(std::memory_order_acquire))) {
        plane = std::make_shared<PalettePlane>();
        plane->fromPack = !packPath.empty();
        plane->factor = factor;
        plane->lastFrame = frame;
        st.texPalettePlanes++;
        const bool wrapS = bitsOf(s.clamp, 0, 2) == 0, wrapT = bitsOf(s.clamp, 2, 2) == 0;
        texup::Algo algo = ui ? texup::Algo::XBrz : upAlgoCfg;
        submitJob([plane, indices, base, W, H, factor, packPath, wrapS, wrapT, algo, log = upLog] {
            std::vector<uint32_t> hd;
            if (!packPath.empty()) {
                std::vector<uint32_t> img;
                uint32_t rw = 0, rh = 0;
                if (texup::readImageFile(packPath, img, rw, rh) && rw && rh)
                    resampleBilinear(img, rw, rh, W * factor, H * factor, hd);
            }
            if (hd.empty()) {
                texup::Algo used = algo;
                if (used == texup::Algo::Auto)
                    used = texup::classify(texup::analyse(base.data(), W, H));
                texup::upscale(base.data(), W, H, factor, used, wrapS, wrapT, hd);
            }
            palhd::buildIndexMap(indices, base, W, H, hd, factor, wrapS, wrapT, plane->map);
            if (log)
                std::fprintf(stderr, "[texup] palette index map %ux%u x%u (%s)\n", W, H, factor,
                             packPath.empty() ? "live upscale" : packPath.c_str());
            plane->ready.store(true, std::memory_order_release);
        });
    }
    // Palette-swapped variants (NPC skins, terrain splats sharing one index plane) often have their own pack image:
    // that file is drawn as is by setupUpscale (exact replacement); it only guides the map for the other steps.
    if (replIndex.count(hash) && texReplace && policy.externalFiles)
        return false;
    if (!plane->ready.load(std::memory_order_acquire)) {
        e.paletteWait = indexHash;
        return false;
    }
    plane->lastFrame = frame;

    UpKey key{};
    key.hash = hash ^ (plane->fromPack ? 0x9E3779B97F4A7C15ull : 0);
    key.factor = plane->factor;
    key.packed = (mxl << 12) | (3u << 16); // kind 3: palette step drawn from an HD index map
    e.upKey = key;
    e.upWanted = true;
    adoptUp(e);
    if (!e.upWanted) // this palette step is cached already (cycles repeat)
        return true;

    uint32_t lut[256];
    palhd::paletteFromDecode(indices, base, lut);
    UpDone d;
    d.key = key;
    d.gen = upGen;
    d.factor = plane->factor;
    d.w = W * plane->factor;
    d.h = H * plane->factor;
    d.replaced = plane->fromPack;
    d.levels.emplace_back();
    palhd::applyPalette(plane->map, lut, d.levels.back());
    if (const char* dump = cstr(runtimeFlags().paletteHdDump); dump && st.texPaletteHd < 32) {
        // debug: the native palette step next to its HD version
        const std::string name = std::string(dump) + "/" + texup::hashName(hash);
        texup::writePngRGBA(name + "_native.png", base.data(), W, H);
        texup::writePngRGBA(name + "_hd.png", d.levels.back().data(), d.w, d.h);
    }
    uint32_t lw = d.w, lh = d.h;
    for (uint32_t l = 1; l <= upChainMxl(W, H, mxl, plane->factor); ++l) {
        std::vector<uint32_t> next;
        texup::downsample2x(d.levels.back().data(), lw, lh, next);
        lw = std::max(1u, lw / 2);
        lh = std::max(1u, lh / 2);
        d.levels.push_back(std::move(next));
    }
    upInflight.insert(key);
    st.texUpPending++;
    pushDone(std::move(d));
    pumpUp();
    adoptUp(e);
    st.texPaletteHd++;
    return true;
}

void GSR_IMPL::decodeLevel(uint32_t psm, uint32_t tbp, uint32_t tbw, uint32_t w, uint32_t h, uint64_t texa,
                           const ClutBuf& clut, uint32_t csa, std::vector<uint32_t>& out) {
    decodeTextureLevel(mem, psm, tbp, tbw, w, h, texa, clut, csa, out);
}

uint64_t GSR_IMPL::hashClut(const ClutBuf& c, uint32_t psm, uint32_t csa) {
    const uint32_t n = (psm == PSM_T8 || psm == PSM_T8H) ? 256u : 16u;
    const uint32_t base = (n == 16) ? csa * 16u : 0u;
    if (!cpuCutsOld) {
        // Four independent FNV-1a lanes (entries i, i + 1, i + 2, i + 3) instead of one chain of n dependent
        // multiplies: the hash is only the texture cache's palette identity, a quarter of the latency per draw.
        uint64_t l[4] = {1469598103934665603ull, 0x9e3779b97f4a7c15ull, 0xc2b2ae3d27d4eb4full, 0x165667b19e3779f9ull};
        for (uint32_t i = 0; i < n; i += 4)
            for (uint32_t j = 0; j < 4; ++j)
                l[j] = (l[j] ^ c.raw[(base + i + j) & 511]) * 1099511628211ull;
        uint64_t h = (l[0] ^ (l[1] * 31) ^ (l[2] * 961) ^ (l[3] * 29791)) * 1099511628211ull;
        h ^= c.is16 ? 0x1111 : 0;
        h ^= (uint64_t)c.cpsm << 40;
        if (runtimeFlags().cpuOffloadVerify) { // a new hash must stand for one old hash (one palette) only
            cpuCutsOld = true;
            const uint64_t old = hashClut(c, psm, csa);
            cpuCutsOld = false;
            ++cpuCuts.clutHashes;
            const auto [it, added] = cpuCuts.clutOld.emplace(h, old);
            cpuCuts.clutCollide += !added && it->second != old;
            if (cpuCuts.clutOld.size() > (1u << 20))
                cpuCuts.clutOld.clear();
        }
        return h;
    }
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < n; ++i) {
        h ^= c.raw[(base + i) & 511];
        h *= 1099511628211ull;
    }
    h ^= c.is16 ? 0x1111 : 0;
    h ^= (uint64_t)c.cpsm << 40;
    return h;
}

uint64_t GSR_IMPL::rawHash(const std::vector<std::pair<uint32_t, uint32_t>>& spans) const {
    uint64_t h = spans.size();
    for (const auto& sp : spans)
        h = h * 0x9e3779b97f4a7c15ull ^ mem.hashBlocks(sp.first, sp.second);
    return h;
}

// The texture of a draw: a render target it samples, a cached texture whose memory is unchanged, or a new decode.
// False: the texture cannot be bound (an invalid or depth format, or the GPU texture could not be made).
bool GSR_IMPL::resolveTexture(const GsDrawState& s, const ClutBuf& clut, TexBind& out, bool uiHint) {
    CpuProfile::Scope profile(cpuProfile, CpuProfile::ResolveTexture);
    const uint64_t t0 = s.tex0;
    TexRequest r;
    r.tbp = (uint32_t)bitsOf(t0, 0, 14);
    r.tbw = (uint32_t)bitsOf(t0, 14, 6);
    r.psm = (uint32_t)bitsOf(t0, 20, 6);
    r.tw = (uint32_t)std::min<uint64_t>(bitsOf(t0, 26, 4), 10);
    r.th = (uint32_t)std::min<uint64_t>(bitsOf(t0, 30, 4), 10);
    r.csa = (uint32_t)bitsOf(t0, 56, 5);
    r.W = 1u << r.tw;
    r.H = 1u << r.th;
    if (!isValidPsm(r.psm) || isZ(r.psm))
        return false;
    // The texture's mip chain: creation, the per-level uploads, HD copies and the shader's LOD clamp all use this one
    // count. A raw TEX1.MXL past the last level the size allows (seen on 1 x 1 and 4 x 4 textures) made texture
    // creation fail validation.
    const uint32_t mxlReg = (uint32_t)bitsOf(s.tex1, 2, 3);
    r.mxl = textureMipLevelMax(r.tw, r.th, mxlReg);
    if (r.mxl != mxlReg) {
        st.texMipClamped++;
        static int mipLogged = 0;
        if (mipLogged < 16 || texLog) {
            ++mipLogged;
            std::fprintf(stderr,
                         "[gsr-tex] TEX1.MXL %u past the %ux%u texture's last level %u (tbp=%u tbw=%u psm=%02x "
                         "tex0=%016llx tex1=%016llx miptbp1=%016llx miptbp2=%016llx frame %llu)\n",
                         mxlReg, r.W, r.H, r.mxl, r.tbp, r.tbw, r.psm, (unsigned long long)t0,
                         (unsigned long long)s.tex1, (unsigned long long)s.miptbp1, (unsigned long long)s.miptbp2,
                         (unsigned long long)frame);
        }
    }

    if (bindTargetTexture(s, r, out))
        return true;

    TexKey key{};
    key.tbp = r.tbp;
    key.tbw = r.tbw;
    key.psm = r.psm;
    key.tw = r.tw;
    key.th = r.th;
    key.mxl = r.mxl;
    r.indexed = isIndexed(r.psm);
    key.clutKind = r.indexed ? (1u | (r.csa << 4)) : 0u;
    key.clutHash = r.indexed ? hashClut(clut, r.psm, r.csa) : 0;
    // TEXA expands 16 and 24-bit colours (also those of a 16-bit CLUT) to 32 bits; CT32 texels do not use it.
    key.texa = (r.psm == PSM_CT32 || r.indexed) && !r.indexed ? 0 : s.texa;
    if (r.psm == PSM_CT32)
        key.texa = 0;
    key.mip1 = r.mxl ? s.miptbp1 : 0;
    key.mip2 = r.mxl ? s.miptbp2 : 0;

    auto it = texCache.find(key);
    if (it != texCache.end()) {
        TexEntry& e = it->second;
        if (cachedTextureValid(s, r, e)) {
            bindCachedTexture(s, clut, r, e, out);
            return true;
        }
        if (texLog)
            logTextureInvalidation(key, e);
        texBytes -= e.bytes;
        texCache.erase(it);
    }
    return decodeTexture(s, clut, r, key, out, uiHint);
}

// Framebuffer as texture: the draw samples memory a render target covers, so it binds the target itself.
bool GSR_IMPL::bindTargetTexture(const GsDrawState& s, const TexRequest& r, TexBind& out) {
    float ox, oy;
    RT* rt = findRTForTexture(r.tbp, r.tbw, r.psm, r.W, r.H, ox, oy);
    if (!rt)
        return false;
    if (rt_sync::lazySyncTarget(*rt))
        syncRows(*rt, rt_sync::sampleRows((uint32_t)oy, r.H, rt->pageH(), (uint32_t)rt->rowStamp.size()));
    else
        syncRT(*rt);
    if (texLog)
        std::fprintf(stderr,
                     "[gsr-tex] sample render target fbp=%u fbw=%u cls=%u as tbp=%u psm=%02x %ux%u tcc=%u texa=%llx\n",
                     rt->fbp, rt->fbw, rt->cls, r.tbp, r.psm, r.W, r.H, (unsigned)bitsOf(s.tex0, 34, 1),
                     (unsigned long long)s.texa);
    out.isRT = true;
    out.rt = rt;
    out.ox = ox;
    out.oy = oy;
    out.mxl = 0;
    st.rtSamples++;
    return true;
}

// The texture's memory holds CT32 pixels read back from a render target.
bool GSR_IMPL::textureFromReadback(const TexRequest& r) {
    return r.psm == PSM_CT32 && r.mxl == 0 && mem.containsReadbackCT32(r.tbp, r.tbw, r.W, r.H);
}

// Whether a cached texture still shows what its memory holds: no target drew over it, and no write since it was
// decoded changed its bytes. Flushes the targets that overlap its memory first.
bool GSR_IMPL::cachedTextureValid(const GsDrawState& s, const TexRequest& r, TexEntry& e) {
    const uint32_t psm = r.psm, mxl = r.mxl, W = r.W, H = r.H;
    bool valid = true;
    // 128x128 is the size of a save game's preview picture.
    if (W == 128 && H == 128 && e.previewVersion != savePreview(e.previewHash).version)
        valid = false;
    if (e.paletteWait) {
        const auto pit = palettePlanes.find(e.paletteWait);
        if (pit == palettePlanes.end() || pit->second->ready.load(std::memory_order_acquire))
            valid = false;
    }
    // The guest may finish loading a thumbnail during its first draw;
    // the EE identifies it at the next input boundary. Rebuild an
    // already-cached pixel-art upscale once after that registration.
    if (W == 128 && H == 128 && e.upWanted && !(e.upKey.packed & (3u << 16)) &&
        (e.upKey.packed & 255u) != (uint32_t)texup::Algo::Smooth && isPhotographicTexture(e.upKey.hash))
        valid = false;
    // GPU draws mark RT rows dirty without advancing the RAM clock.
    // Flush overlapping rows before the clock shortcut, or a decoded
    // fallback (e.g. a shifted-row alias) can reuse pre-draw pixels.
    {
        CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureCoherenceFlush);
        // Both the alias search and every level's flush act only on a dirty target whose rows overlap a span. One
        // pass over the targets with the spans' union says whether any can (most draws: none), instead of one pass
        // per mip level and one for the alias.
        bool touched = true;
        if (!cpuCutsOld && !e.spans.empty()) {
            uint32_t ulo = ~0u, uhi = 0;
            bool ordered = true;
            for (const auto& sp : e.spans) {
                ordered &= sp.first <= sp.second;
                ulo = std::min(ulo, sp.first);
                uhi = std::max(uhi, sp.second);
            }
            if (ordered) {
                touched = false;
                for (const auto& rt : rts) {
                    if (!rt->dirty)
                        continue;
                    uint32_t lo, hi;
                    rowSpan(*rt, rt->dy0, std::min(rt->dy1, rt->h), lo, hi);
                    if (!(hi < ulo || lo > uhi)) {
                        touched = true;
                        break;
                    }
                }
            }
        }
        RT* aliased = touched ? aliasedTarget(psm, mxl, e.spans) : nullptr;
        if (!touched && runtimeFlags().cpuOffloadVerify) {
            ++cpuCuts.flushSkipped;
            bool any = aliasedTarget(psm, mxl, e.spans) != nullptr;
            for (const auto& rt : rts) {
                if (!rt->dirty)
                    continue;
                uint32_t lo, hi;
                rowSpan(*rt, rt->dy0, std::min(rt->dy1, rt->h), lo, hi);
                for (const auto& sp : e.spans)
                    any |= !(hi < sp.first || lo > sp.second);
            }
            cpuCuts.flushDiffer += any;
        }
        if (!touched) {
            if (e.aliasTarget)
                valid = false; // the target was read back: memory is authoritative again
        } else if (aliased) {
            // Built from the target's GPU copy: current until the target changes again.
            if (e.aliasTarget != aliased || e.aliasWrites != aliased->writes)
                valid = false;
        } else {
            if (e.aliasTarget)
                valid = false; // the target was read back: memory is authoritative again
            for (uint32_t level = 0; level < e.spans.size(); ++level) {
                const auto& sp = e.spans[level];
                const auto rect = textureMemoryRect(psm, r.tbp, r.tbw, W, H, s.miptbp1, s.miptbp2, level);
                flushForRead(sp.first, sp.second, &rect);
            }
        }
    }
    if (valid && e.checkedClock != mem.clock()) {
        CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureStampCheck);
        bool written = false;
        for (auto& sp : e.spans)
            if (mem.maxStamp(sp.first, sp.second - sp.first + 1) > e.stamp) {
                written = true;
                break;
            }
        // The game re-uploads most textures every frame. Identical bytes keep the decoded, created and
        // upscaled texture; only a real content change decodes again.
        if (written && (rawHash(e.spans) != e.rawHash || textureFromReadback(r) != e.fromReadback))
            valid = false;
        else {
            if (written) {
                e.stamp = mem.clock();
                st.textureRevalidated++;
            }
            e.checkedClock = mem.clock();
        }
    }
    return valid;
}

// A cache hit: the entry's (upscaled when ready) texture and what the draw needs to know about it.
void GSR_IMPL::bindCachedTexture(const GsDrawState& s, const ClutBuf& clut, const TexRequest& r, TexEntry& e,
                                 TexBind& out) {
    const uint32_t mxl = r.mxl;
    if (cfg.onTexture && !e.cpu.empty()) {
        TextureEvent ev;
        ev.tex0 = s.tex0;
        ev.tex1 = s.tex1;
        ev.texa = s.texa;
        ev.clamp = s.clamp;
        ev.miptbp1 = s.miptbp1;
        ev.miptbp2 = s.miptbp2;
        ev.width = e.w;
        ev.height = e.h;
        ev.mipLevels = mxl + 1;
        ev.cached = true;
        for (uint32_t l = 0; l <= mxl && l < 7 && l < e.cpu.size(); ++l) {
            ev.level[l] = e.cpu[l].data();
            ev.levelW[l] = std::max(1u, e.w >> l);
            ev.levelH[l] = std::max(1u, e.h >> l);
        }
        ev.clutRaw = clut.raw;
        ev.clutCpsm = clut.cpsm;
        ev.frame = frame;
        {
            CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureCallback);
            cfg.onTexture(ev);
        }
    }
    e.lastFrame = frame;
    if (e.upWanted) {
        pumpUp();
        adoptUp(e);
    }
    if (e.up) {
        e.up->lastFrame = frame;
        out.srv = e.up->tex.get();
        out.factor = e.up->factor;
        out.materialSrv = e.up->material.get();
        out.materialClass = e.up->materialClass;
        out.mxl = upDrawMxl(mxl, *e.up);
    } else {
        out.srv = e.tex.get();
        out.mxl = mxl;
        if (e.upWanted)
            st.texUpNativeDraws++;
    }
    out.fontAtlas = e.fontAtlas;
    out.menuArtwork = e.menuArtwork;
    out.titleArtwork = hud::titleArtwork(e.previewHash);
    out.volcanicLava = e.volcanicLava;
    std::copy(e.averageColor, e.averageColor + 3, out.averageColor);
    out.minimumAlpha = e.minimumAlpha;
    out.reflectionTexture = e.reflectionTexture;
    st.textureCacheHits++;
}

// GSR_TEXLOG: which block of a cached texture was written since it was decoded.
void GSR_IMPL::logTextureInvalidation(const TexKey& key, const TexEntry& e) {
    uint32_t wb = 0;
    uint64_t ws = 0;
    for (auto& sp : e.spans)
        for (uint32_t b = sp.first; b <= sp.second; ++b)
            if (mem.blockStamp(b) > e.stamp && mem.blockStamp(b) > ws) {
                ws = mem.blockStamp(b);
                wb = b;
            }
    std::fprintf(stderr,
                 "[gsr-tex] invalidate tbp=%u psm=%u %ux%u spans=%u..%u entryStamp=%llu newest block %u "
                 "stamp %llu (clock %llu)\n",
                 key.tbp, key.psm, 1u << key.tw, 1u << key.th, e.spans[0].first, e.spans[0].second,
                 (unsigned long long)e.stamp, wb, (unsigned long long)ws, (unsigned long long)mem.clock());
}

// A cache miss: decode every level from GS memory, create the texture (and its HD replacement or upscale), cache it.
bool GSR_IMPL::decodeTexture(const GsDrawState& s, const ClutBuf& clut, const TexRequest& r, const TexKey& key,
                             TexBind& out, bool uiHint) {
    const uint32_t tbp = r.tbp, tbw = r.tbw, psm = r.psm, csa = r.csa, W = r.W, H = r.H, mxl = r.mxl;
    // A single-level texture over render target memory is copied from the target's GPU image (no readback).
    RT* aliased = nullptr;
    if (mxl == 0) {
        uint32_t lo, hi;
        spanBlocks(psm, tbp, std::max(tbw, 1u), 0, 0, W, H, lo, hi);
        aliased = aliasedTarget(psm, mxl, {{lo, hi}});
    }
    std::vector<std::pair<uint32_t, uint32_t>> spans;
    std::vector<std::vector<uint32_t>> levels;
    std::vector<uint32_t> lw, lh;
    for (uint32_t l = 0; l <= mxl; ++l) {
        const uint32_t w = std::max(1u, W >> l), h = std::max(1u, H >> l);
        uint32_t lbp = tbp, lbw = tbw;
        if (l > 0) {
            // MIPTBP1 holds levels 1..3, MIPTBP2 levels 4..6: 14 bits base and 6 bits width each, 20 bits apart.
            const uint64_t m = (l <= 3) ? s.miptbp1 : s.miptbp2;
            const uint32_t k = (l - 1) % 3;
            lbp = (uint32_t)bitsOf(m, 20 * k, 14);
            lbw = (uint32_t)bitsOf(m, 20 * k + 14, 6);
        }
        uint32_t lo, hi;
        spanBlocks(psm, lbp, std::max(lbw, 1u), 0, 0, w, h, lo, hi);
        spans.push_back({lo, hi});
        if (!aliased) {
            CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureCoherenceFlush);
            const VramRect rect{psm, lbp, std::max(lbw, 1u), 0, 0, w, h};
            flushForRead(lo, hi, &rect);
        }
        levels.emplace_back();
        {
            CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureDecode);
            decodeLevel(psm, lbp, lbw, w, h, s.texa, clut, csa, levels.back());
        }
        lw.push_back(w);
        lh.push_back(h);
    }
    SlotAnimation anim;
    noteSlotAnimation(r, levels[0], anim);
    const bool hlHit = smoothMenuHighlight(s, r, levels[0], anim.volatileSlot);
    if (hlHit)
        anim.decodedHashValid = false; // Replacement identity follows the smoothed pixels.
    if (texLog)
        std::fprintf(stderr, "[gsr-tex] decode f%llu tbp=%u tbw=%u psm=%02x %ux%u csa=%u clut=%016llx%s\n",
                     (unsigned long long)frame, tbp, tbw, psm, W, H, csa, (unsigned long long)key.clutHash,
                     anim.volatileSlot ? " VOLATILE" : "");
    uint64_t bytes = 0;
    for (uint32_t l = 0; l <= mxl; ++l)
        bytes += (uint64_t)lw[l] * lh[l] * 4;
    if (cfg.onTexture) {
        TextureEvent ev;
        ev.tex0 = s.tex0;
        ev.tex1 = s.tex1;
        ev.texa = s.texa;
        ev.clamp = s.clamp;
        ev.miptbp1 = s.miptbp1;
        ev.miptbp2 = s.miptbp2;
        ev.width = W;
        ev.height = H;
        ev.mipLevels = mxl + 1;
        for (uint32_t l = 0; l <= mxl && l < 7; ++l) {
            ev.level[l] = levels[l].data();
            ev.levelW[l] = lw[l];
            ev.levelH[l] = lh[l];
        }
        ev.clutRaw = clut.raw;
        ev.clutCpsm = clut.cpsm;
        ev.frame = frame;
        {
            CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureCallback);
            cfg.onTexture(ev);
        }
    }
    TexEntry e;
    e.w = W;
    e.h = H;
    // Order of the Flame's converted Volcanic floor is a solid terrain layer. Identify the tile before HD replacement.
    e.volcanicLava =
        W == 128 && H == 128 && !aliased && texup::hashContentRgb(levels[0].data(), W, H) == 0x199a9a29d73f6afdull;
    if ((modernWater || rayShadows || rayReflections || rayGlobalIllumination) && !levels.empty() && !levels[0].empty())
        sampleRayMaterial(s, r, levels[0], e);
    std::copy(e.averageColor, e.averageColor + 3, out.averageColor);
    out.minimumAlpha = e.minimumAlpha;
    out.reflectionTexture = e.reflectionTexture;
    if (cfg.onTexture)
        e.cpu = levels;
    {
        CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureCreate);
        // aliased: target blocks are copied in afterwards
        e.tex = createSampledTexture(levels.data(), lw.data(), lh.data(), mxl + 1, aliased != nullptr, "gs texture");
        if (!e.tex)
            return false;
    }
    if (aliased) {
        copyAliasedBlocks(*aliased, e.tex, tbp, tbw, W, H);
        e.aliasTarget = aliased;
        e.aliasWrites = aliased->writes;
    }
    e.stamp = mem.clock();
    e.checkedClock = mem.clock();
    e.lastFrame = frame;
    e.bytes = bytes;
    e.rawHash = rawHash(spans);
    e.spans = std::move(spans);
    e.fromReadback = textureFromReadback(r);
    { // Explicit runtime atlases also apply when automatic upscaling is off.
        CpuProfile::Scope detail(cpuProfile, CpuProfile::TextureUpscale);
        // A saved pack image must not replace live HUD pixels, whether the GPU supplied them directly or through RAM.
        if (!aliased && !e.fromReadback &&
            !(anim.paletteOnly && !hlHit &&
              setupPaletteHd(e, anim.paletteIndices, anim.paletteIndexHash, levels[0], W, H, mxl, s, uiHint)))
            setupUpscale(e, levels[0], W, H, mxl, s, uiHint, anim.volatileSlot,
                         anim.decodedHashValid ? &anim.decodedHash : nullptr);
    }
    out.srv = e.tex.get();
    out.mxl = mxl;
    out.fontAtlas = e.fontAtlas;
    out.menuArtwork = e.menuArtwork;
    out.titleArtwork = hud::titleArtwork(e.previewHash);
    out.volcanicLava = e.volcanicLava;
    if (e.up) {
        e.up->lastFrame = frame;
        out.srv = e.up->tex.get();
        out.factor = e.up->factor;
        out.materialSrv = e.up->material.get();
        out.materialClass = e.up->materialClass;
        out.mxl = upDrawMxl(out.mxl, *e.up);
    } else if (e.upWanted)
        st.texUpNativeDraws++;
    texBytes += bytes;
    texCache[key] = std::move(e);
    st.textureDecodes++;
    return true;
}

// --- palette / pixel animated textures: a texture-memory slot whose decoded content keeps changing
// ("volatile": the highlighted menu entry, palette cycled water / fire). Content hashing only starts once a
// slot was re-decoded; slots the game merely re-uploads unchanged every frame (the title background tiles)
// never become volatile.
void GSR_IMPL::noteSlotAnimation(const TexRequest& r, const std::vector<uint32_t>& level0, SlotAnimation& a) {
    const uint32_t tbp = r.tbp, tbw = r.tbw, psm = r.psm, W = r.W, H = r.H;
    const bool indexed = r.indexed;
    // In frames: a slot is volatile after 3 content changes within 90 frames, and stops being volatile after 600
    // frames without a decode.
    constexpr uint64_t kVolatileWindow = 90, kVolatileExpiry = 600;
    const uint64_t slotKey = ((uint64_t)tbp << 40) ^ ((uint64_t)tbw << 32) ^ ((uint64_t)psm << 24) ^
                             ((uint64_t)r.tw << 12) ^ ((uint64_t)r.th << 4) ^ ((uint64_t)(indexed ? 1 : 0));
    SlotInfo& sl = slots[slotKey];
    if (sl.isVolatile && frame - sl.lastDecode > kVolatileExpiry) {
        sl.isVolatile = false;
        sl.count = sl.changes = sl.sameRun = 0;
        sl.hashValid = false;
    }
    if (frame - sl.windowStart > kVolatileWindow) {
        sl.windowStart = frame;
        sl.count = sl.changes = sl.sameRun = 0;
        sl.hashValid = false;
    }
    ++sl.count;
    sl.lastDecode = frame;
    if (!sl.isVolatile &&
        sl.sameRun < 6) // after 6 identical re-decodes the slot is a plain re-upload: stop hashing for this window
    {
        const uint64_t h = texup::hashContent(level0.data(), W, H);
        a.decodedHash = h;
        a.decodedHashValid = true;
        if (sl.hashValid && h != sl.lastHash) {
            sl.changes++;
            sl.sameRun = 0;
        } else if (sl.hashValid)
            sl.sameRun++;
        sl.lastHash = h;
        sl.hashValid = true;
    }
    if (!sl.isVolatile && sl.changes >= 3) {
        sl.isVolatile = true;
        st.texVolatile++;
        if (texLog || texDump)
            std::fprintf(
                stderr, "[gsr-tex] volatile (content changed %u times in %llu frames): tbp=%u psm=%02x %ux%u%s\n",
                sl.changes, (unsigned long long)(frame - sl.windowStart), tbp, psm, W, H, indexed ? " indexed" : "");
        if (texDump && !dumpDir.empty()) {
            if (std::FILE* vf = std::fopen((dumpDir + "/volatile.txt").c_str(), "ab")) {
                std::fprintf(vf, "tbp=%u psm=%02x %ux%u %s\n", tbp, psm, W, H,
                             indexed ? "palette-animated (not dumped, never replaced)"
                                     : "pixel-animated (not dumped, never replaced)");
                std::fclose(vf);
            }
        }
    }
    a.volatileSlot = sl.isVolatile;
    // Palette-only animation: the indices did not change since the last decode of this slot, only the CLUT.
    if (a.volatileSlot && indexed && texPaletteHd) {
        palhd::decodeIndexPlane(mem, psm, tbp, tbw, W, H, a.paletteIndices);
        const uint64_t ih = palhd::hashIndexPlane(a.paletteIndices, W, H, psm);
        a.paletteOnly = sl.indexValid && sl.lastIndexHash == ih;
        a.paletteIndexHash = ih;
        sl.lastIndexHash = ih;
        sl.indexValid = true;
    }
}

// --- smooth_menu_highlight: the highlighted menu entry is a 128x128 fire cellular automaton (T8 heat map +
// CT16 glow, both rewritten every frame) drawn as an additive sprite (ALPHA = Cs*As + Cd) with nearest
// sampling. A TV blurred the 1-texel checkerboard it produces; on a PC it is noise. True: level0 was smoothed.
bool GSR_IMPL::smoothMenuHighlight(const GsDrawState& s, const TexRequest& r, std::vector<uint32_t>& level0,
                                   bool volatileSlot) {
    const uint32_t tbp = r.tbp, psm = r.psm, W = r.W, H = r.H, mxl = r.mxl;
    constexpr uint64_t kAdditiveAlpha = 0x48; // ALPHA (Cs - 0) * As + Cd
    if (const char* hd = cstr(runtimeFlags().hlDump)) {
        static int cand = 0;
        if (cand < 40 && W == 128 && H == 128 && mxl == 0 && (psm == PSM_T8 || psm == PSM_CT16) &&
            (s.flags & DF_SPRITE) && (s.flags & DF_ABE) && (s.alpha & 0xFF) == kAdditiveAlpha) {
            char nm[512];
            std::snprintf(nm, sizeof nm, "%s/cand_%d_tbp%u_psm%02x%s.png", hd, cand++, tbp, psm,
                          volatileSlot ? "_vol" : "");
            texup::writePngRGBA(nm, level0.data(), W, H);
        }
    }
    const bool hlShape = W == 128 && H == 128 && mxl == 0 && (psm == PSM_T8 || psm == PSM_CT16) &&
                         (s.flags & DF_SPRITE) && (s.flags & DF_ABE) && (s.alpha & 0xFF) == kAdditiveAlpha;
    // the fire heat map (T8, volatile) starts a highlight frame; the stable CT16 glyph-outline overlay drawn with
    // the same state in that frame belongs to it
    const bool hlHit =
        smoothHL && hlShape && ((volatileSlot && psm == PSM_T8) || (psm == PSM_CT16 && frame - hlFrame <= 1));
    if (smoothHL && hlShape && volatileSlot && psm == PSM_T8)
        hlFrame = frame;
    if (hlHit) {
        static int hlDumped = 0;
        const char* hd = cstr(runtimeFlags().hlDump);
        if (hd && hlDumped < 6) {
            char nm[512];
            std::snprintf(nm, sizeof nm, "%s/hl_%d_%02x_before.png", hd, hlDumped, psm);
            texup::writePngRGBA(nm, level0.data(), W, H);
        }
        smoothBinomial3(level0, W, H);
        if (hd && hlDumped < 6) {
            char nm[512];
            std::snprintf(nm, sizeof nm, "%s/hl_%d_%02x_after.png", hd, hlDumped, psm);
            texup::writePngRGBA(nm, level0.data(), W, H);
            hlDumped++;
        }
        st.hlSmoothed++;
    }
    return hlHit;
}

// What the ray passes need from a texture: a small copy for reflections (shared by identical copies), its minimum
// alpha and its average colour.
void GSR_IMPL::sampleRayMaterial(const GsDrawState& s, const TexRequest& r, const std::vector<uint32_t>& level0,
                                 TexEntry& e) {
    const uint32_t W = r.W, H = r.H;
    constexpr size_t kMaxReflectionTextures = 256;
    if (engineWorldOpen && !(s.zbuf & (1ull << 32))) { // ZBUF.ZMSK clear: a depth-writing world surface
        // Owned material texels survive the current view and GS slot reuse.
        // Never use a per-triangle average as reflected surface detail.
        uint64_t hash = 14695981039346656037ull;
        surface::Texture texture;
        texture.pixels.resize(surface::Texture::size * surface::Texture::size);
        for (unsigned y = 0; y < surface::Texture::size; ++y)
            for (unsigned x = 0; x < surface::Texture::size; ++x) {
                auto pixel = level0[size_t(y * H / surface::Texture::size) * W + x * W / surface::Texture::size];
                texture.pixels[y * surface::Texture::size + x] = pixel;
                hash ^= pixel;
                hash *= 1099511628211ull;
            }
        auto existing = reflectionTextureHashes.find(hash);
        if (existing != reflectionTextureHashes.end())
            e.reflectionTexture = existing->second;
        else if (reflectionTextures.size() < kMaxReflectionTextures) {
            e.reflectionTexture = uint32_t(reflectionTextures.size());
            texture.identity = hash;
            reflectionTextures.push_back(std::move(texture));
            reflectionTextureHashes[hash] = e.reflectionTexture;
        }
    }
    e.minimumAlpha = 255;
    for (auto pixel : level0)
        e.minimumAlpha = std::min(e.minimumAlpha, uint8_t(pixel >> 24));
    double sum[3]{};
    uint64_t samples = 0;
    const size_t step = std::max<size_t>(1, level0.size() / 256); // about 256 samples
    for (size_t i = 0; i < level0.size(); i += step) {
        const auto color = level0[i];
        if ((color >> 24) == 0)
            continue;
        for (unsigned c = 0; c < 3; ++c)
            sum[c] += float((color >> (c * 8)) & 255) / 255.f;
        ++samples;
    }
    if (samples)
        for (unsigned c = 0; c < 3; ++c)
            e.averageColor[c] = float(sum[c] / samples);
}

void GSR_IMPL::flushTexCaches() {
    texCache.clear();
    texBytes = 0;
    upCache.clear();
    palettePlanes.clear();
    upBytes = 0;
    upInflight.clear();
    st.texUpPending = 0;
    menuKeys.clear();
    menuNext = 0; // the menu pictures are built again with the new settings
    menuPlanned = 0;
    ++upGen; // results of jobs still running on the pool are dropped when they arrive
}

} // namespace gsr
