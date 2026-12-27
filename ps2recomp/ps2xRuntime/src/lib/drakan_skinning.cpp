// Native vertex skinning. See drakan_skinning.h.
#include "drakan_skinning.h"

#include "drakan_region.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_bus_cuts.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace drakan_skinning {
namespace {

using drakan_region::guestAddress;
const uint32_t kSkin = guestAddress(0x116990u), kNormals = guestAddress(0x185a00u);
const uint32_t kNormalsCaller = guestAddress(0x116e44u);                   // the normal loop behind it
const uint32_t kAfterBounds = guestAddress(0x116e20u);                     // the first group of the normals
const uint32_t kEpilogue = guestAddress(0x116f6cu);                        // no normals to do
const uint32_t kMesh = guestAddress(0x4da734u);                            // pointer to the mesh being posed
const uint32_t kWeights = guestAddress(0x4e0088u);                         // float per weight byte
const uint32_t kLowest = guestAddress(0x519b3cu), kHighest = kLowest + 4u; // start of the bounds

constexpr uint32_t kFrame = 320u, kUncached = 0x20000000u, kNormalsDone = 0x00800000u;
constexpr uint32_t kLoopCycles = 32u; // the recompiled loops' charge per pass
// Model instance: +8 flags, +0x10 level of detail, +0xd4 object (+0xb4 cloth), +0x120 pointer to the position buffer,
// +0x134 bounds (lowest corner, then the three edge vectors).
// Mesh: +0x24 positions, +0xbc table of levels (16 bytes: +4 groups, +12 group count), +0xd4 influences.
// Group (24 bytes): +8 first vertex, +12 vertex count.
// Influences of a vertex (12 bytes): four times weight index and bone, then their count.

bool g_verify = false;
PS2Runtime::RecompiledFunction g_skin = nullptr, g_normals = nullptr;
uint64_t g_models = 0, g_vertices = 0, g_left = 0, g_compared = 0, g_differ = 0;
std::chrono::steady_clock::time_point g_nextReport{};

struct Word {
    uint32_t at, value;
};
std::vector<Word> g_expected; // verification: what the original has to write, in order
std::vector<__m128> g_positions;

struct Guest {
    uint8_t* ram;
    R5900Context* ctx;
    PS2Runtime* rt;
    uint32_t rd(uint32_t a) const { return Ps2Rd32(ram, rt, ctx, a); }
    float rf(uint32_t a) const { return std::bit_cast<float>(rd(a)); }
    void wr(uint32_t a, uint32_t v) const { Ps2Wr32(ram, rt, ctx, a, v); }
    void wq(uint32_t a, __m128i v) const { Ps2Wr128(ram, rt, ctx, a & ~15u, v); }
    uint8_t* block(uint32_t a, uint64_t bytes) const {
        const uint32_t at = bytes <= PS2_RAM_SIZE ? Ps2DirectRamOffset(a, uint32_t(bytes)) : kPs2NotDirectRam;
        return at == kPs2NotDirectRam ? nullptr : ram + at;
    }
};

// The bone matrices as host memory: `count` of them can be read.
struct Palette {
    const uint8_t* at = nullptr;
    uint32_t count = 0;
};
Palette paletteAt(const Guest& g, uint32_t address) {
    if (address & 15u)
        return {};
    if (const uint8_t* p = Ps2ScratchAt(address, 16u))
        return {p, (PS2_SCRATCHPAD_SIZE - (address - PS2_SCRATCHPAD_BASE)) / 64u};
    return {g.block(address, 256u * 64u), 256u};
}

template <int Lane>
inline __m128 lane(__m128 v) {
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(Lane, Lane, Lane, Lane));
}
inline __m128 row(const uint8_t* matrix, int n) {
    return _mm_loadu_ps(reinterpret_cast<const float*>(matrix + 16 * n));
}
template <int Lane>
inline __m128 addScaled(__m128 acc, __m128 m, __m128 v) {
    return ps2_vadd(acc, ps2_vmul(m, lane<Lane>(v)));
}

struct Group {
    int32_t first, end;
};
bool groupsOf(const Guest& g, uint32_t mesh, uint32_t level, std::vector<Group>& out) {
    out.clear();
    const uint32_t entry = g.rd(mesh + 0xbcu) + level * 16u;
    const int32_t count = int32_t(g.rd(entry + 12u));
    if (count > 4096)
        return false;
    uint32_t at = g.rd(entry + 4u);
    for (int32_t i = 0; i < count; ++i, at += 24u) {
        const int32_t first = int32_t(g.rd(at + 8u)), end = int32_t(uint32_t(first) + g.rd(at + 12u));
        if (first < 0 || end > 0x100000)
            return false;
        out.push_back({first, end});
    }
    return true;
}

struct Posed {
    __m128 low, high;
    uint32_t cycles = 0, vertices = 0;
};

// The position loop. Nothing is written to the guest: false leaves everything to the original.
bool pose(const Guest& g, uint32_t paletteAddress, const std::vector<Group>& groups, bool blend, Posed& out) {
    const Palette palette = paletteAt(g, paletteAddress);
    const uint32_t mesh = g.rd(kMesh);
    const uint8_t* const weights = g.block(kWeights, 256u * 4u);
    if (!palette.at || !weights)
        return false;
    out.low = _mm_set_ps(0.0f, g.rf(kLowest), g.rf(kLowest), g.rf(kLowest));
    out.high = _mm_set_ps(0.0f, g.rf(kHighest), g.rf(kHighest), g.rf(kHighest));
    const __m128 one = _mm_set1_ps(1.0f), zero = _mm_setzero_ps();
    g_positions.clear();
    for (const Group& group : groups) {
        out.cycles += kLoopCycles;
        if (group.first >= group.end)
            continue;
        const uint32_t count = uint32_t(group.end - group.first), skip = uint32_t(group.first) * 12u;
        const uint8_t* source = g.block(g.rd(mesh + 0x24u) + skip, uint64_t(count) * 12u);
        const uint8_t* influence = g.block(g.rd(mesh + 0xd4u) + skip, uint64_t(count) * 12u);
        if (!source || !influence)
            return false;
        for (uint32_t n = 0; n < count; ++n, source += 12, influence += 12) {
            float p[3];
            int32_t bones;
            std::memcpy(p, source, 12);
            std::memcpy(&bones, influence + 8, 4);
            const __m128 v = _mm_set_ps(0.0f, p[2], p[1], p[0]);
            __m128 acc = zero;
            if (blend) {
                if (bones > 4)
                    return false;
                for (int32_t b = 0; b < bones; ++b) {
                    const uint32_t bone = influence[2 * b + 1];
                    if (bone >= palette.count)
                        return false;
                    float w;
                    std::memcpy(&w, weights + 4u * influence[2 * b], 4);
                    const __m128 weight = _mm_set1_ps(w);
                    const uint8_t* const m = palette.at + 64u * bone;
                    const __m128 r0 = ps2_vmul(row(m, 0), weight), r1 = ps2_vmul(row(m, 1), weight);
                    const __m128 r2 = ps2_vmul(row(m, 2), weight), r3 = ps2_vmul(row(m, 3), weight);
                    acc = addScaled<0>(acc, r0, v);
                    acc = addScaled<1>(acc, r1, v);
                    acc = addScaled<2>(acc, r2, v);
                    acc = ps2_vadd(acc, ps2_vmul(r3, one));
                    out.cycles += b + 1 < bones ? kLoopCycles : 0u;
                }
            } else if (bones > 0) {
                const uint32_t bone = influence[1];
                if (bone >= palette.count)
                    return false;
                const uint8_t* const m = palette.at + 64u * bone;
                acc = addScaled<0>(acc, row(m, 0), v);
                acc = addScaled<1>(acc, row(m, 1), v);
                acc = addScaled<2>(acc, row(m, 2), v);
                acc = ps2_vadd(acc, ps2_vmul(row(m, 3), one));
            }
            acc = ps2_vadd(acc, zero);
            out.low = _mm_min_ps(out.low, acc);
            out.high = _mm_max_ps(out.high, acc);
            g_positions.push_back(acc);
        }
        out.cycles += kLoopCycles * (count - 1u);
        out.vertices += count;
    }
    out.cycles -= groups.empty() ? 0u : kLoopCycles; // the last pass of a loop does not branch back
    return true;
}

// The object's bounds as the routine stores them: the lowest corner and three edge vectors along the axes.
void boundsWords(uint32_t model, const Posed& p, Word (&out)[12]) {
    alignas(16) float low[4], high[4];
    _mm_store_ps(low, p.low);
    _mm_store_ps(high, p.high);
    for (uint32_t k = 0; k < 12; ++k)
        out[k] = {model + 0x134u + 4u * k, 0u};
    for (uint32_t k = 0; k < 3; ++k) {
        out[k].value = std::bit_cast<uint32_t>(low[k]);
        out[3 + 4 * k].value = std::bit_cast<uint32_t>(FPU_SUB_S(high[k], low[k]));
    }
}

void report() {
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextReport)
        return;
    g_nextReport = now + std::chrono::seconds(5);
    std::fprintf(stderr,
                 "[skinning] %llu models, %llu vertices native, %llu models left to the guest; %llu words compared, "
                 "%llu differ\n",
                 (unsigned long long)g_models, (unsigned long long)g_vertices, (unsigned long long)g_left,
                 (unsigned long long)g_compared, (unsigned long long)g_differ);
}

void compareExpected(const Guest& g, uint32_t model) {
    std::unordered_set<uint32_t> seen; // two groups can write the same place: the last one counts
    for (size_t n = g_expected.size(); n-- > 0;) {
        const Word& w = g_expected[n];
        if (!seen.insert(w.at & 0x1fffffffu).second)
            continue;
        ++g_compared;
        const uint32_t guest = g.rd(w.at);
        if (guest != w.value && ++g_differ <= 20)
            std::fprintf(stderr, "[skinning] model %08x at %08x: guest %08x native %08x\n", model, w.at, guest,
                         w.value);
    }
}

void skinHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    if (ctx->pc != kSkin) {
        g_skin(ram, ctx, rt);
        return;
    }
    const Guest g{ram, ctx, rt};
    const uint32_t model = GPR_U32(ctx, 4), palette = GPR_U32(ctx, 5), ra = GPR_U32(ctx, 31);
    const uint32_t level = g.rd(model + 0x10u);
    static std::vector<Group> groups; // the game thread only
    Posed posed;
    const bool cloth = g.rd(g.rd(model + 0xd4u) + 0xb4u) != 0u;
    const bool ours = !cloth && groupsOf(g, g.rd(kMesh), level, groups) && pose(g, palette, groups, level == 0u, posed);
    const uint32_t target = ours ? g.rd(g.rd(model + 0x120u)) | kUncached : 0u;
    // every group writes from the start of the buffer
    uint32_t longest = 0;
    if (ours)
        for (const Group& group : groups)
            longest = std::max(longest, group.end > group.first ? uint32_t(group.end - group.first) : 0u);
    uint8_t* const to = ours ? g.block(target, uint64_t(longest) * 12u) : nullptr;
    if (!ours || !to) {
        ++g_left;
        g_expected.clear();
        g_skin(ram, ctx, rt);
        if (g_verify && ctx->pc == ra)
            compareExpected(g, model); // the normals
        if (g_verify)
            report();
        return;
    }
    ++g_models;
    g_vertices += posed.vertices;
    Word bounds[12];
    boundsWords(model, posed, bounds);
    if (g_verify) {
        g_expected.clear();
        const __m128* p = g_positions.data();
        for (const Group& group : groups)
            for (int32_t n = 0; n < group.end - group.first; ++n, ++p) {
                alignas(16) uint32_t w[4];
                _mm_store_ps(reinterpret_cast<float*>(w), *p);
                for (uint32_t k = 0; k < 3; ++k)
                    g_expected.push_back({target + 12u * uint32_t(n) + 4u * k, w[k]});
            }
        g_expected.insert(g_expected.end(), std::begin(bounds), std::end(bounds));
        g_skin(ram, ctx, rt);
        if (ctx->pc == ra)
            compareExpected(g, model);
        report();
        return;
    }
    const __m128* p = g_positions.data();
    for (const Group& group : groups)
        for (int32_t n = 0; n < group.end - group.first; ++n, ++p)
            std::memcpy(to + 12u * uint32_t(n), p, 12);
    for (const Word& w : bounds)
        g.wr(w.at, w.value);

    // The routine's frame, as its epilogue reads it back.
    const uint32_t sp = GPR_U32(ctx, 29) - kFrame;
    constexpr uint32_t kSaved[][2] = {{31, 304}, {30, 288}, {23, 272}, {22, 256}, {21, 240},
                                      {20, 224}, {19, 208}, {18, 192}, {17, 176}, {16, 160}};
    for (const auto& [reg, at] : kSaved)
        g.wq(sp + at, GPR_VEC(ctx, reg));
    SET_GPR_S32(ctx, 29, int32_t(sp));
    SET_GPR_U64(ctx, 30, GPR_U64(ctx, 5));
    SET_GPR_U64(ctx, 20, GPR_U64(ctx, 4));
    const uint32_t flags = g.rd(model + 8u);
    ctx->pc = kEpilogue;
    if (level == 0u || !(flags & kNormalsDone)) {
        g.wr(model + 8u, flags | kNormalsDone);
        const uint32_t entry = g.rd(g.rd(kMesh) + 0xbcu) + level * 16u;
        SET_GPR_S32(ctx, 18, int32_t(g.rd(entry + 12u)));
        SET_GPR_S32(ctx, 19, int32_t(g.rd(entry + 4u)));
        SET_GPR_S32(ctx, 23, int32_t(guestAddress(0x4e0000u)));
        if (GPR_S32(ctx, 18) > 0)
            ctx->pc = kAfterBounds;
    }
    if (rt->cpTick(posed.cycles))
        return; // the scheduler comes back to this point of the original
    g_skin(ram, ctx, rt);
}

void normalsHook(uint8_t* ram, R5900Context* ctx, PS2Runtime* rt) {
    const bool ours = GPR_U32(ctx, 31) == kNormalsCaller;
    g_normals(ram, ctx, rt);
    if (!ours || ctx->pc != kNormalsCaller)
        return;
    const int32_t first = GPR_S32(ctx, 16), end = GPR_S32(ctx, 21);
    if (first < 0 || first >= end || end > 0x100000)
        return;
    const Guest g{ram, ctx, rt};
    const uint32_t count = uint32_t(end - first), target = GPR_U32(ctx, 2) | kUncached;
    const Palette palette = paletteAt(g, GPR_U32(ctx, 30));
    const uint8_t* source = g.block(GPR_U32(ctx, 17), uint64_t(count) * 4u);
    const uint8_t* influence = g.block(g.rd(g.rd(kMesh) + 0xd4u) + uint32_t(first) * 12u, uint64_t(count) * 12u);
    uint8_t* const to = g.block(target, uint64_t(count) * 4u);
    if (!palette.at || !source || !influence || !to)
        return;
    const __m128 toFloat = _mm_set1_ps(std::bit_cast<float>(0x3c010204u)); // 1/127
    const __m128 toByte = _mm_set1_ps(std::bit_cast<float>(0x42fe0000u));  // 127
    const __m128 zero = _mm_setzero_ps(), onlyW = _mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0));
    static std::vector<uint32_t> words;
    words.resize(count);
    for (uint32_t n = 0; n < count; ++n, source += 4, influence += 12) {
        uint32_t packed;
        int32_t bones;
        std::memcpy(&packed, source, 4);
        std::memcpy(&bones, influence + 8, 4);
        const __m128 v = ps2_vmul(_mm_cvtepi32_ps(_mm_cvtepi8_epi32(_mm_cvtsi32_si128(int(packed)))), toFloat);
        __m128 acc = zero;
        if (bones > 0) {
            const uint32_t bone = influence[1];
            if (bone >= palette.count)
                return;
            const uint8_t* const m = palette.at + 64u * bone;
            acc = addScaled<0>(acc, row(m, 0), v);
            acc = addScaled<1>(acc, row(m, 1), v);
            acc = addScaled<2>(acc, row(m, 2), v);
            acc = _mm_blendv_ps(acc, ps2_vadd(acc, ps2_vmul(v, _mm_set1_ps(1.0f))), onlyW);
        }
        const __m128 scaled = ps2_vmul(ps2_vadd(acc, zero), toByte);
        __m128i whole = _mm_cvttps_epi32(scaled); // FTOI0: out of range saturates by the sign
        const __m128i over = _mm_cmpeq_epi32(whole, _mm_set1_epi32(int(0x80000000u)));
        whole = _mm_xor_si128(whole, _mm_andnot_si128(_mm_srai_epi32(_mm_castps_si128(scaled), 31), over));
        words[n] = uint32_t(_mm_cvtsi128_si32(_mm_shuffle_epi8(whole, _mm_set1_epi32(0x0c080400))));
    }
    if (g_verify) {
        for (uint32_t n = 0; n < count; ++n)
            g_expected.push_back({target + 4u * n, words[n]});
        return;
    }
    std::memcpy(to, words.data(), size_t(count) * 4u);
    SET_GPR_S32(ctx, 21, first); // the loop finds nothing left to do
    (void)rt->cpTick(kLoopCycles * (count - 1u));
}

} // namespace

void install(PS2Runtime& rt) {
    if constexpr (!drakan_region::supports(drakan_region::Feature::VertexLighting))
        return;
    static std::atomic<bool> installed{false};
    if (installed.exchange(true))
        return;
    const char* on = std::getenv("DRAKAN_NATIVE_SKINNING");
    if ((on && *on == '0') || !rt.hasFunction(kSkin) || !rt.hasFunction(kNormals)) {
        std::fprintf(stderr, "[skinning] native skinning off\n");
        return;
    }
    const char* verify = std::getenv("DRAKAN_NATIVE_SKINNING_VERIFY");
    g_verify = verify && *verify == '1';
    g_skin = rt.lookupFunction(kSkin);
    g_normals = rt.lookupFunction(kNormals);
    rt.replaceFunction(kSkin, &skinHook);
    rt.replaceFunction(kNormals, &normalsHook);
    std::fprintf(stderr, "[skinning] native skinning on%s\n", g_verify ? ", compared with the original" : "");
}

} // namespace drakan_skinning
