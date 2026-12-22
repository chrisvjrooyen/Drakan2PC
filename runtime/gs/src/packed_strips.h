#pragma once
// Packed vertex groups of a triangle strip (GIF tag registers ST, RGBAQ, FOG, XYZ2: one 64-byte group per vertex, how
// the game's VU1 microprogram sends nearly all of the world) turned into draw vertices in one pass.
//
// The register path converts every vertex three times (once per triangle it is in) through the vertex queue. Here a
// vertex is converted once and stored for its three triangles. The output is the same bytes in the same order
// (gsr_test_packed_strips; GSR_STREAM_CUTS_VERIFY=1 compares both in a running game). Only for primitives with Gouraud
// shading and ST coordinates; the caller keeps the register path for everything else.
//
// Also here: the bounds of a draw's vertices, taken in one pass instead of two scalar ones.
#include "gs_internal.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#define GSR_PACKED_STRIPS_SSE2 1
#endif

namespace gsr::packed_strips {

inline constexpr uint32_t kGroupBytes = 64;
// expand() writes whole 16-byte lanes: this many bytes past the last vertex may be overwritten.
inline constexpr uint32_t kOverrun = 4;

struct Offset {
    int32_t x = 0, y = 0; // XYOFFSET, 12.4 fixed point
};

inline bool drawsAt(const uint8_t* group) { // XYZ2 without ADC
    return (group[48 + 13] & 0x80) == 0;    // bit 111 of the quadword
}

// The draw vertex of one group.
inline DrawVertex vertexOf(const uint8_t* group, Offset offset) {
    const auto word = [&](uint32_t at) {
        uint32_t v;
        std::memcpy(&v, group + at, 4);
        return v;
    };
    DrawVertex d;
    std::memcpy(&d.s, group, 12);
    d.r = group[16];
    d.g = group[20];
    d.b = group[24];
    d.a = group[28];
    d.fog = (float)((word(44) >> 4) & 0xFF);
    d.x = (float)((int32_t)(word(48) & 0xFFFF) - offset.x) * (1.0f / 16.0f);
    d.y = (float)((int32_t)(word(52) & 0xFFFF) - offset.y) * (1.0f / 16.0f);
    d.z = (float)word(56);
    return d;
}

// The index of the first group that completes a drawn triangle, or `groups` when none does. `queued`: the vertices
// of the strip already in the queue (0 to 2).
inline uint32_t firstDrawn(const uint8_t* data, uint32_t groups, uint32_t queued) {
    for (uint32_t i = queued < 2 ? 2 - queued : 0; i < groups; ++i)
        if (drawsAt(data + i * kGroupBytes))
            return i;
    return groups;
}

struct Counts {
    uint32_t primitives = 0; // drawing kicks (Stats::primitives)
    uint32_t triangles = 0;  // triangles written
};

// Appends the triangles of `groups` strip vertices to `out` (room for 3 * groups vertices and kOverrun bytes).
// `queue`: the `queued` vertices before them. dropWrapped: leave out triangles wider than the GS can draw
// (wrappedTriangle).
inline Counts expandScalar(const uint8_t* data, uint32_t groups, Offset offset, const DrawVertex* queue,
                           uint32_t queued, bool dropWrapped, DrawVertex* out) {
    Counts n;
    DrawVertex a{}, b{};
    if (queued == 1)
        b = queue[0];
    else if (queued >= 2)
        a = queue[0], b = queue[1];
    uint32_t have = std::min(queued, 2u);
    for (uint32_t i = 0; i < groups; ++i, data += kGroupBytes) {
        const DrawVertex c = vertexOf(data, offset);
        if (have < 2)
            ++have;
        else if (drawsAt(data)) {
            ++n.primitives;
            if (!dropWrapped || !wrappedTriangle(a.x, a.y, b.x, b.y, c.x, c.y)) {
                out[0] = a;
                out[1] = b;
                out[2] = c;
                out += 3;
                ++n.triangles;
            }
        }
        a = b;
        b = c;
    }
    return n;
}

#if defined(GSR_PACKED_STRIPS_SSE2)
struct Lanes {
    __m128 pos, color, tex; // x y z fog | r g b a | s t q and a word that the next vertex overwrites
};

inline Lanes lanesOf(const uint8_t* group, __m128i offset) {
    const __m128i color = _mm_loadu_si128(reinterpret_cast<const __m128i*>(group + 16));
    const __m128i xyz = _mm_loadu_si128(reinterpret_cast<const __m128i*>(group + 48));
    uint32_t z, fog;
    std::memcpy(&z, group + 56, 4);
    std::memcpy(&fog, group + 44, 4);
    // x and y: 16 bits in words 0 and 1, less the offset, in sixteenths (exact in a float)
    __m128i xy = _mm_and_si128(xyz, _mm_setr_epi32(0xFFFF, 0xFFFF, 0, 0));
    const __m128 xyf = _mm_mul_ps(_mm_cvtepi32_ps(_mm_sub_epi32(xy, offset)), _mm_set1_ps(1.0f / 16.0f));
    const __m128 zf = _mm_cvtsi64_ss(_mm_setzero_ps(), (long long)z); // unsigned: rounded once
    const __m128 ff = _mm_cvtsi32_ss(_mm_setzero_ps(), (int)((fog >> 4) & 0xFF));
    Lanes v;
    v.pos = _mm_movelh_ps(xyf, _mm_unpacklo_ps(zf, ff));
    v.color = _mm_cvtepi32_ps(_mm_and_si128(color, _mm_set1_epi32(0xFF)));
    v.tex = _mm_loadu_ps(reinterpret_cast<const float*>(group));
    return v;
}

inline Lanes lanesOf(const DrawVertex& d) {
    Lanes v;
    v.pos = _mm_loadu_ps(&d.x);
    v.color = _mm_loadu_ps(&d.r);
    v.tex = _mm_setr_ps(d.s, d.t, d.q, 0.0f);
    return v;
}

inline void store(float* out, const Lanes& v) { // 44 bytes and 4 more
    _mm_storeu_ps(out, v.pos);
    _mm_storeu_ps(out + 4, v.color);
    _mm_storeu_ps(out + 8, v.tex);
}
#endif

inline Counts expand(const uint8_t* data, uint32_t groups, Offset offset, const DrawVertex* queue, uint32_t queued,
                     bool dropWrapped, DrawVertex* out) {
#if defined(GSR_PACKED_STRIPS_SSE2)
    Counts n;
    const __m128i ofs = _mm_setr_epi32(offset.x, offset.y, 0, 0);
    Lanes a{}, b{};
    if (queued == 1)
        b = lanesOf(queue[0]);
    else if (queued >= 2)
        a = lanesOf(queue[0]), b = lanesOf(queue[1]);
    uint32_t i = 0;
    for (uint32_t have = std::min(queued, 2u); have < 2 && i < groups; ++have, ++i, data += kGroupBytes) {
        a = b;
        b = lanesOf(data, ofs);
    }
    float* to = &out[0].x;
    const __m128 limit = _mm_set1_ps(kWrappedTriangleSpan);
    for (; i < groups; ++i, data += kGroupBytes) {
        const Lanes c = lanesOf(data, ofs);
        if (drawsAt(data)) {
            ++n.primitives;
            bool keep = true;
            if (dropWrapped) {
                const __m128 lo = _mm_min_ps(_mm_min_ps(a.pos, b.pos), c.pos);
                const __m128 hi = _mm_max_ps(_mm_max_ps(a.pos, b.pos), c.pos);
                keep = (_mm_movemask_ps(_mm_cmpgt_ps(_mm_sub_ps(hi, lo), limit)) & 3) == 0;
            }
            if (keep) {
                store(to, a);
                store(to + 11, b);
                store(to + 22, c);
                to += 33;
                ++n.triangles;
            }
        }
        a = b;
        b = c;
    }
    return n;
#else
    return expandScalar(data, groups, offset, queue, queued, dropWrapped, out);
#endif
}

// ---- bounds of a draw ----

struct Bounds {
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    float minFog = 255.0f, minAlpha = 255.0f;
};

inline Bounds boundsScalar(const DrawVertex* v, uint32_t count) {
    Bounds b;
    for (uint32_t i = 0; i < count; ++i) {
        b.minx = std::min(b.minx, v[i].x);
        b.maxx = std::max(b.maxx, v[i].x);
        b.miny = std::min(b.miny, v[i].y);
        b.maxy = std::max(b.maxy, v[i].y);
        b.minFog = std::min(b.minFog, v[i].fog);
        b.minAlpha = std::min(b.minAlpha, v[i].a);
    }
    return b;
}

inline Bounds boundsOf(const DrawVertex* v, uint32_t count) {
#if defined(GSR_PACKED_STRIPS_SSE2)
    // (operand order as std::min / std::max: a value that does not compare keeps the running bound)
    __m128 lo0 = _mm_setr_ps(1e30f, 1e30f, 0.0f, 255.0f), hi0 = _mm_set1_ps(-1e30f), color0 = _mm_set1_ps(255.0f);
    __m128 lo1 = lo0, hi1 = hi0, color1 = color0;
    uint32_t i = 0;
    for (; i + 2 <= count; i += 2) {
        const __m128 p = _mm_loadu_ps(&v[i].x), q = _mm_loadu_ps(&v[i + 1].x); // x y z fog
        lo0 = _mm_min_ps(p, lo0);
        hi0 = _mm_max_ps(p, hi0);
        color0 = _mm_min_ps(_mm_loadu_ps(&v[i].r), color0);
        lo1 = _mm_min_ps(q, lo1);
        hi1 = _mm_max_ps(q, hi1);
        color1 = _mm_min_ps(_mm_loadu_ps(&v[i + 1].r), color1);
    }
    if (i < count) {
        const __m128 p = _mm_loadu_ps(&v[i].x);
        lo0 = _mm_min_ps(p, lo0);
        hi0 = _mm_max_ps(p, hi0);
        color0 = _mm_min_ps(_mm_loadu_ps(&v[i].r), color0);
    }
    alignas(16) float lo[4], hi[4], color[4];
    _mm_store_ps(lo, _mm_min_ps(lo1, lo0));
    _mm_store_ps(hi, _mm_max_ps(hi1, hi0));
    _mm_store_ps(color, _mm_min_ps(color1, color0));
    return {lo[0], lo[1], hi[0], hi[1], lo[3], color[3]};
#else
    return boundsScalar(v, count);
#endif
}

} // namespace gsr::packed_strips
