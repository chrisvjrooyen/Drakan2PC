// Packed strip vertices (packed_strips.h), a draw's bounds and the palette tables (clut_load.h), without a GPU: random
// runs are decoded with the short form and with the plain per-vertex form of the register path, and must give the same
// bytes, the same counts and the same end state whatever is queued before the run, whichever vertices carry ADC and
// wherever a run is cut in two.
#include "clut_load.h"
#include "packed_strips.h"

#include <cstdio>
#include <random>
#include <vector>

namespace ps = gsr::packed_strips;
using gsr::DrawVertex;

namespace {
int g_fail = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        ++g_fail;
        std::printf("  [FAIL] %s\n", what);
    }
}

std::mt19937 rng(20261222);
uint32_t any(uint32_t n) {
    return (uint32_t)(rng() % n);
}

void put(std::vector<uint8_t>& v, size_t at, uint32_t word) {
    std::memcpy(v.data() + at, &word, 4);
}

float coordinate() {
    return (float)((int)any(4001) - 2000) / 37.0f;
}

// One vertex: every unused bit of the packet is random, as the game's packets are not clean either.
void makeGroup(std::vector<uint8_t>& v, size_t at, bool adc, bool wide) {
    for (uint32_t i = 0; i < 16; ++i)
        put(v, at + i * 4, rng());
    const float s = coordinate(), t = coordinate(), q = coordinate();
    std::memcpy(v.data() + at, &s, 4);
    std::memcpy(v.data() + at + 4, &t, 4);
    std::memcpy(v.data() + at + 8, &q, 4);
    const uint32_t x = wide ? any(0x10000) : 0x7000 + any(0x2000), y = wide ? any(0x10000) : 0x7000 + any(0x1c00);
    put(v, at + 48, x | (rng() << 16));
    put(v, at + 52, y | (rng() << 16));
    const uint32_t z = any(3) == 0 ? 0xFFFFFFFFu - any(300) : rng();
    put(v, at + 56, z);
    uint32_t top;
    std::memcpy(&top, v.data() + at + 60, 4);
    put(v, at + 60, (top & ~0x8000u) | (adc ? 0x8000u : 0u));
}

// The register path as gs_core.cpp has it for a Gouraud strip with ST: a queue of three vertices.
struct Plain {
    std::vector<DrawVertex> queue, out;
    uint32_t primitives = 0, triangles = 0;
    void kick(const uint8_t* g, ps::Offset o, bool dropWrapped) {
        const auto word = [&](uint32_t at) {
            uint32_t v;
            std::memcpy(&v, g + at, 4);
            return v;
        };
        uint64_t fogHigh, xyzHigh;
        std::memcpy(&fogHigh, g + 40, 8);
        std::memcpy(&xyzHigh, g + 56, 8);
        DrawVertex d;
        d.x = ((int)(word(48) & 0xFFFF) - o.x) * (1.0f / 16.0f);
        d.y = ((int)(word(52) & 0xFFFF) - o.y) * (1.0f / 16.0f);
        d.z = (float)(uint32_t)xyzHigh;
        d.fog = (uint8_t)((fogHigh >> 36) & 0xFF);
        d.r = g[16];
        d.g = g[20];
        d.b = g[24];
        d.a = g[28];
        std::memcpy(&d.s, g, 4);
        std::memcpy(&d.t, g + 4, 4);
        std::memcpy(&d.q, g + 8, 4);
        queue.push_back(d);
        if (queue.size() < 3)
            return;
        if (!((xyzHigh >> 47) & 1)) {
            ++primitives;
            const auto &a = queue[0], &b = queue[1], &c = queue[2];
            if (!dropWrapped || !gsr::wrappedTriangle(a.x, a.y, b.x, b.y, c.x, c.y)) {
                out.insert(out.end(), queue.begin(), queue.end());
                ++triangles;
            }
        }
        queue.erase(queue.begin());
    }
};

bool sameVertex(const DrawVertex& a, const DrawVertex& b) {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

void strips() {
    std::printf("strip runs\n");
    uint64_t runs = 0, vertices = 0, dropped = 0;
    bool equal = true, counts = true, ends = true, inside = true, first = true;
    for (int round = 0; round < 20000; ++round) {
        const uint32_t groups = 2 + any(round % 50 == 0 ? 400 : 40), queued = any(3);
        const uint32_t adcOdds = any(4) == 0 ? 2 : 12;
        const bool wide = any(3) == 0, drop = any(2) == 0;
        std::vector<uint8_t> data((size_t)(groups + queued) * ps::kGroupBytes + 1);
        const size_t shift = any(2); // packets are not aligned
        for (uint32_t i = 0; i < groups + queued; ++i)
            makeGroup(data, shift + (size_t)i * 64, i < 2 ? any(2) == 0 : any(adcOdds) == 0, wide);
        const ps::Offset offset{(int32_t)any(0x10000), (int32_t)any(0x10000)};
        const uint8_t* in = data.data() + shift;
        Plain plain;
        for (uint32_t i = 0; i < queued; ++i)
            plain.kick(in + i * 64, offset, drop);
        plain.out.clear();
        plain.primitives = plain.triangles = 0;
        const std::vector<DrawVertex> before = plain.queue;
        for (uint32_t i = 0; i < groups; ++i)
            plain.kick(in + (queued + i) * 64, offset, drop);

        const uint8_t* run = in + queued * 64;
        std::vector<DrawVertex> a(3 * groups + 2), b(3 * groups + 2);
        std::memset(a.data(), 0x5A, a.size() * sizeof(DrawVertex));
        std::memset(b.data(), 0x5A, b.size() * sizeof(DrawVertex));
        const ps::Counts fast = ps::expand(run, groups, offset, before.data(), queued, drop, a.data());
        const ps::Counts slow = ps::expandScalar(run, groups, offset, before.data(), queued, drop, b.data());
        const size_t n = plain.out.size();
        for (const auto& c : {fast, slow})
            counts &= c.primitives == plain.primitives && c.triangles == plain.triangles;
        equal &= std::memcmp(a.data(), plain.out.data(), n * sizeof(DrawVertex)) == 0 &&
                 std::memcmp(b.data(), plain.out.data(), n * sizeof(DrawVertex)) == 0;
        // no write past the last vertex but the promised few bytes
        const auto* tail = reinterpret_cast<const uint8_t*>(a.data() + n);
        for (size_t i = ps::kOverrun; i < 2 * sizeof(DrawVertex) && n + 2 <= a.size(); ++i)
            inside &= tail[i] == 0x5A;
        ends &= sameVertex(plain.queue[0], ps::vertexOf(run + (groups - 2) * 64, offset)) &&
                sameVertex(plain.queue[1], ps::vertexOf(run + (groups - 1) * 64, offset));
        first &= (ps::firstDrawn(run, groups, queued) < groups) == (plain.primitives != 0);
        ++runs;
        vertices += groups;
        dropped += plain.primitives - plain.triangles;
    }
    std::printf("  %llu runs, %llu vertices, %llu wrapped triangles\n", (unsigned long long)runs,
                (unsigned long long)vertices, (unsigned long long)dropped);
    check(equal, "the vertices are the register path's, byte for byte");
    check(counts, "primitives and triangles are counted as there");
    check(ends, "the last two vertices are the queue afterwards");
    check(inside, "nothing is written past the promised overrun");
    check(first, "firstDrawn says whether anything draws");
    check(dropped > 1000, "wrapped triangles occur in the test");
}

void bounds() {
    std::printf("bounds\n");
    bool equal = true;
    for (int round = 0; round < 5000; ++round) {
        std::vector<DrawVertex> v(any(70));
        for (auto& d : v) {
            d = DrawVertex{};
            d.x = coordinate() * 40;
            d.y = coordinate() * 40;
            d.z = (float)rng();
            d.fog = (float)any(256);
            d.r = (float)any(90);
            d.a = 100.0f + (float)any(156);
        }
        const ps::Bounds a = ps::boundsOf(v.data(), (uint32_t)v.size());
        const ps::Bounds b = ps::boundsScalar(v.data(), (uint32_t)v.size());
        equal &= a.minx == b.minx && a.miny == b.miny && a.maxx == b.maxx && a.maxy == b.maxy && a.minFog == b.minFog &&
                 a.minAlpha == b.minAlpha;
    }
    check(equal, "both forms give the same bounds");
}

void palettes() {
    std::printf("palettes\n");
    std::vector<uint8_t> vram(gsr::kVramSize);
    for (size_t i = 0; i < vram.size(); i += 4)
        put(vram, i, rng());
    bool equal = true, wraps = true;
    for (const uint32_t psm : {gsr::PSM_CT32, gsr::PSM_CT24, gsr::PSM_CT16, gsr::PSM_CT16S})
        for (const bool is8 : {false, true})
            for (int round = 0; round < 200; ++round) {
                const uint32_t cbp = any(16384);
                uint32_t out[256];
                const bool done = gsr::clut_load::load(vram.data(), gsr::kVramSize, cbp, psm, is8, out);
                wraps &= done == (cbp <= 16384 - 32);
                if (!done)
                    continue;
                const bool is16 = psm == gsr::PSM_CT16 || psm == gsr::PSM_CT16S;
                for (uint32_t j = 0; j < (is8 ? 256u : 16u); ++j) {
                    // as in gs_core.cpp: the pixel of the entry, then its address
                    const uint32_t r = (j & ~0x18u) | ((j & 8u) << 1) | ((j & 0x10u) >> 1);
                    const uint32_t x = is8 ? r & 15 : is16 ? j & 15 : j & 7;
                    const uint32_t y = is8 ? r >> 4 : is16 ? 0 : j >> 3;
                    uint32_t shift = 0;
                    uint32_t want = 0;
                    const uint32_t at = gsr::pixelAddr(psm, cbp, 1, x, y, &shift);
                    std::memcpy(&want, vram.data() + (at & (gsr::kVramSize - 1)), is16 ? 2 : 4);
                    if (psm == gsr::PSM_CT24)
                        want &= 0xFFFFFF;
                    equal &= out[j] == want;
                }
            }
    check(equal, "every entry is the one the pixel address gives");
    check(wraps, "a page around the end of the memory is left to the plain path");
}
} // namespace

int main() {
    strips();
    bounds();
    palettes();
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
