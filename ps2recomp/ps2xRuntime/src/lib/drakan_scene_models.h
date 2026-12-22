#pragma once
#include "drakan_local_character_view.h"
#include <chrono>
#include <gsr/scene_models.h>
#include "runtime/object_motion_capture.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <string>
#include <cstdlib>
#include <vector>

namespace drakan_scene_models {
struct Layout {
    uint32_t cameraPosition = 0x4dadc4u;
    uint32_t databaseList = 0x4dade8u;
    uint32_t modelResources = 0x4dae20u;
    uint32_t textureResources = 0x4db280u;
    uint32_t objectResources = 0x4db4c0u;
    uint32_t terrain = 0x4dc110u;
    uint32_t rigidModelVtable = 0x519a00u;
    uint32_t objectVtable = 0x51b8b0u;
    uint32_t modelVtable = 0x51cc98u;
    uint32_t textureVtable = 0x51cfe8u;
    uint32_t poseUpdate = 0x106aa8u;
};
inline constexpr Layout kReferenceLayout{};

inline bool enabled = false;
inline std::set<uint32_t> live;
inline std::unordered_map<uint32_t, uint64_t> generations;
inline uint64_t nextGeneration = 0;
// Bumped with every change of `live` / `generations`: Capture walks a flat copy of both and rebuilds it when this (or
// the size of `live`) differs. Code that edits the two containers directly must bump it as well.
inline uint64_t liveEpoch = 0;
inline void constructed(uint32_t p) {
    if (enabled) {
        p &= 0x1fffffffu;
        live.insert(p);
        generations[p] = ++nextGeneration;
        ++liveEpoch;
    }
}
inline void destroyed(uint32_t p) {
    p &= 0x1fffffffu;
    live.erase(p);
    generations.erase(p);
    ++liveEpoch;
}
// The objects the latest snapshot describes, by address (sorted): its instances, and in a motion-only snapshot those
// left out because they stand still, both without those that are see-through. The renderer takes their motion from the
// snapshots (model_motion.h) or, standing still, from the camera, so their draws need not be tracked vertex by vertex
// as well (drakan_object_motion.cpp).
inline std::vector<uint32_t> described;
inline bool describes(uint32_t object) {
    return enabled && std::binary_search(described.begin(), described.end(), object & 0x1fffffffu);
}
// DRAKAN_SCENE_CAPTURE_FAST=0 keeps the per-capture work of the first implementation (every source array hashed in
// full, the live set walked as a tree, untextured triangles recounted) for comparisons; see Capture::fast.
inline bool captureFastDefault() {
    static const bool on = [] {
        const char* value = std::getenv("DRAKAN_SCENE_CAPTURE_FAST");
        return !(value && value[0] == '0');
    }();
    return on;
}
struct Reader {
    const uint8_t* ram;
    uint32_t size;
    const Layout& layout = kReferenceLayout;
    bool span(uint32_t p, uint64_t n) const { return ram && p >= 0x100000 && n <= size && p <= size - n; }
    uint32_t u(uint32_t p) const {
        uint32_t v;
        std::memcpy(&v, ram + p, 4);
        return v;
    }
    uint16_t h(uint32_t p) const {
        uint16_t v;
        std::memcpy(&v, ram + p, 2);
        return v;
    }
    float f(uint32_t p) const {
        float v;
        std::memcpy(&v, ram + p, 4);
        return v;
    }
    uint32_t resourceClass(uint32_t object, uint32_t database) const {
        if (!span(object, 0x14) || !span(database, 0x14))
            return 0;
        const uint32_t index = h(object + 0x10);
        if (index == 0xffff || index > u(database + 0x10))
            return 0;
        const uint64_t record = uint64_t(u(database + 8)) + uint64_t(index) * 0x24;
        if (record > UINT32_MAX || !span(uint32_t(record), 0x24))
            return 0;
        return u(uint32_t(record) + 8);
    }
    std::map<uint32_t, uint32_t> resources(uint32_t manager, uint32_t vt, uint32_t alternate = 0) const {
        std::map<uint32_t, uint32_t> out;
        if (!span(manager, 0x220))
            return out;
        std::set<uint32_t> seen;
        for (unsigned b = 0; b < 128; ++b) {
            uint32_t p = u(manager + 0x20 + b * 4);
            while (span(p, 0xc8) && seen.size() < 8192 && seen.insert(p).second) {
                if ((u(p + 0x18) == vt || (alternate && u(p + 0x18) == alternate)) && (u(p + 8) & 3) == 3)
                    out[u(p)] = p;
                p = u(p + 20);
            }
        }
        return out;
    }
};
// Interpolate the same split triangles and holes exported by native terrain.
// Selecting lighting from the cell's top-left height makes it pop off as the
// camera crosses a steep slope even while the actual ground stays below it.
inline bool layerGround(const Reader& r, uint32_t layer, float x, float z, float& ground) {
    const auto w = r.u(layer + 0x1c), h = r.u(layer + 0x20), flags = r.u(layer + 0x50);
    if (!std::isfinite(x) || !std::isfinite(z) || x < 0 || z < 0 || x >= w || z >= h)
        return false;
    const auto ix = uint32_t(x), iz = uint32_t(z), quads = r.u(layer + 0x24), heights = r.u(layer + 0x28);
    const uint64_t qa = uint64_t(quads) + (uint64_t(iz) * w + ix) * 4;
    if (qa > UINT32_MAX || !r.span(uint32_t(qa), 2))
        return false;
    const auto q = r.h(uint32_t(qa));
    const float fx = x - ix, fz = z - iz;
    // Same diagonal as drakan_scene_geometry: bit 0 cleared splits along (x+1,z)-(x,z+1).
    const bool first = !(q & 1) ? fx + fz <= 1 : fx <= fz;
    if (q & (first ? 0x50 : 0xa0))
        return false;
    float y[4];
    const uint32_t indices[] = {iz * (w + 1) + ix, (iz + 1) * (w + 1) + ix, iz * (w + 1) + ix + 1,
                                (iz + 1) * (w + 1) + ix + 1};
    for (unsigned i = 0; i < 4; ++i) {
        const uint64_t at = uint64_t(heights) + ((flags & 0x400000) ? 0 : uint64_t(indices[i]) * 2);
        if (at > UINT32_MAX || !r.span(uint32_t(at), 2))
            return false;
        y[i] = r.h(uint32_t(at)) * 2.f - 65536.f;
    }
    const float v = !(q & 1) ? (first ? y[0] * (1 - fx - fz) + y[1] * fz + y[2] * fx
                                      : y[2] * (1 - fz) + y[1] * (1 - fx) + y[3] * (fx + fz - 1))
                             : (first ? y[0] * (1 - fz) + y[1] * (fz - fx) + y[3] * fx
                                      : y[0] * (1 - fx) + y[3] * fz + y[2] * (fx - fz));
    ground = r.f(layer + 12) + v;
    return std::isfinite(ground);
}
// Identities, topology and cache keys are only compared within one run, so the wide hash is enough.
inline uint64_t hashBytes(uint64_t h, const void* p, size_t n) {
    return drakan_object_motion::captureHashWide(h, p, n);
}
// Resource addresses/IDs can be reused before the next level poll. Validate the pose-independent source once per
// resource/LOD per capture: rebuilding strips/maps is expensive, hashing their owned metadata is not. Animated
// position bytes are deliberately excluded so ordinary poses continue to use the indexed template fast path.
// `sampling` 0 hashes every byte. N > 0 is the cheap form Capture uses between full checks: all metadata (types,
// counts, pointers, LOD and part tables, the material library) in full, but of each large array (positions, faces, UVs,
// strip orders and strip UVs) only its first and last 64 bytes and every Nth 64-byte block. A model streamed in over
// another at the same address changes nearly every block; a single edited value is found by the next full check.
inline uint64_t meshContentSignature(const Reader& r, uint32_t m, uint32_t slot, bool staticPositions = false,
                                     unsigned sampling = 0) {
    if (!r.span(m, 0xc8))
        return 0;
    uint64_t hash = 14695981039346656037ull;
    auto range = [&](uint64_t address, uint64_t bytes) {
        const bool valid = address <= UINT32_MAX && r.span(uint32_t(address), bytes);
        hash = hashBytes(hash, &address, sizeof(address));
        hash = hashBytes(hash, &bytes, sizeof(bytes));
        hash = hashBytes(hash, &valid, sizeof(valid));
        if (valid)
            hash = hashBytes(hash, r.ram + address, size_t(bytes));
    };
    auto bulk = [&](uint64_t address, uint64_t bytes) {
        if (!sampling || bytes <= 512) {
            range(address, bytes);
            return;
        }
        const bool valid = address <= UINT32_MAX && r.span(uint32_t(address), bytes);
        hash = hashBytes(hash, &address, sizeof(address));
        hash = hashBytes(hash, &bytes, sizeof(bytes));
        hash = hashBytes(hash, &valid, sizeof(valid));
        if (!valid)
            return;
        const uint8_t* p = r.ram + address;
        hash = hashBytes(hash, p, 64);
        hash = hashBytes(hash, p + bytes - 64, 64);
        const uint64_t step = 64ull * sampling;
        for (uint64_t at = step; at + 128 <= bytes; at += step)
            hash = hashBytes(hash, p + at, 64);
    };
    range(m + 0x18, 0x2c); // type, source counts/pointers and material library
    uint32_t nv = r.u(m + 0x1c), nf = r.u(m + 0x20), first = 0, vertexFirst = 0;
    if (r.u(m + 0x40) > 4096)
        return 0;
    if (r.u(m + 0x18) == r.layout.rigidModelVtable) {
        const auto lods = r.u(m + 0xbc), count = r.u(m + 0xc4);
        if (count > 64 || slot >= count || !r.span(lods, uint64_t(count) * 16))
            return 0;
        range(uint64_t(lods) + slot * 16, 16);
        const auto descriptor = r.u(lods + slot * 16 + 4);
        if (!r.span(descriptor, 24))
            return 0;
        range(descriptor, 24);
        const auto vertexStart = r.u(descriptor + 8), vertices = r.u(descriptor + 12);
        first = r.u(descriptor + 16);
        const auto faces = r.u(descriptor + 20);
        if (vertexStart > nv || vertices > nv - vertexStart || first > nf || faces > nf - first)
            return 0;
        nf = faces;
        nv = vertices;
        vertexFirst = vertexStart;
    }
    if (!nv || nv > 65535 || !nf || nf > 100000)
        return 0;
    if (staticPositions)
        bulk(uint64_t(r.u(m + 0x24)) + uint64_t(vertexFirst) * 12, uint64_t(nv) * 12);
    bulk(uint64_t(r.u(m + 0x28)) + uint64_t(first) * 12, uint64_t(nf) * 12);
    bulk(uint64_t(r.u(m + 0x30)) + uint64_t(first) * 32, uint64_t(nf) * 32);
    range(r.u(m + 0x38), uint64_t(r.u(m + 0x40)) * 4);
    const auto slots = r.u(m + 0xa8);
    range(m + 0xa8, 4);
    if (r.span(slots, 4)) {
        const uint64_t prepared = uint64_t(r.u(slots)) + uint64_t(slot) * 40;
        range(prepared, 40);
        if (prepared <= UINT32_MAX && r.span(uint32_t(prepared), 40)) {
            const auto p = uint32_t(prepared), parts = r.u(p + 16), count = r.u(p + 12), groups = r.u(p + 4);
            if (count <= 4096 && groups <= 256 && r.span(parts, uint64_t(count) * 48)) {
                range(r.u(p + 8), uint64_t(groups) * 4);
                range(parts, uint64_t(count) * 48);
                for (unsigned i = 0; i < count; ++i) {
                    const auto part = parts + i * 48, selectors = r.u(part + 8), vertices = r.u(part + 16);
                    if (selectors > 256 || vertices > 1048576)
                        continue;
                    range(r.u(part + 12), uint64_t(selectors) * 2);
                    bulk(r.u(part + 20), vertices);
                    bulk(r.u(part + 28), uint64_t(vertices) * 8);
                }
            }
        }
    }
    return hash;
}
inline uint64_t key(unsigned material, std::array<uint16_t, 3> v) {
    if (v[0] > v[1])
        std::swap(v[0], v[1]);
    if (v[1] > v[2])
        std::swap(v[1], v[2]);
    if (v[0] > v[1])
        std::swap(v[0], v[1]);
    return uint64_t(material) << 48 | uint64_t(v[2]) << 32 | uint64_t(v[1]) << 16 | v[0];
}
// Conservative fallback until the native sky owner is exported explicitly.
// Generated sky spheres are camera-centred backgrounds, not physical blockers.
// Require the complete large spherical shell; size or camera proximity alone
// would incorrectly discard scenery, weapons and other camera-linked models.
inline bool cameraBackdrop(const gsr::SceneModelMesh& mesh, const float* transform, const float* camera) {
    if (mesh.nativeId >> 16 || mesh.triangles.empty())
        return false;
    for (unsigned c = 0; c < 3; ++c)
        if (!std::isfinite(camera[c]) || !std::isfinite(transform[c * 4 + 3]) ||
            std::abs(transform[c * 4 + 3] - camera[c]) > .125f)
            return false;
    float minimum = INFINITY, maximum = 0, lo[3]{INFINITY, INFINITY, INFINITY}, hi[3]{-INFINITY, -INFINITY, -INFINITY};
    for (const auto& triangle : mesh.triangles)
        for (const auto& p : triangle.position) {
            float q[3];
            for (unsigned c = 0; c < 3; ++c) {
                q[c] = transform[c * 4] * p[0] + transform[c * 4 + 1] * p[1] + transform[c * 4 + 2] * p[2];
                if (!std::isfinite(q[c]))
                    return false;
                lo[c] = std::min(lo[c], q[c]);
                hi[c] = std::max(hi[c], q[c]);
            }
            const float radius = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
            if (!std::isfinite(radius))
                return false;
            minimum = std::min(minimum, radius);
            maximum = std::max(maximum, radius);
        }
    if (minimum < 8192 || maximum > minimum * 1.001f)
        return false;
    for (unsigned c = 0; c < 3; ++c)
        if (lo[c] > -.99f * maximum || hi[c] < .99f * maximum)
            return false;
    return true;
}
// Classification belongs to the lifetime of the object and its immutable mesh.
// The native sky transform can trail the current camera during movement. Once
// proven camera-centred, retain the classification until that identity or basis
// changes; never relax the initial geometric/camera test for ordinary scenery.
class BackdropTracker {
    struct Entry {
        uint64_t generation, mesh;
        std::array<float, 9> basis;
    };
    std::map<uint32_t, Entry> entries;

public:
    void clear() { entries.clear(); }
    bool exclude(const gsr::SceneModelMesh& mesh, const gsr::SceneModelInstance& instance, const float* camera,
                 bool eligible) {
        std::array<float, 9> basis{};
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned c = 0; c < 3; ++c)
                basis[r * 3 + c] = instance.transform[r * 4 + c];
        auto found = entries.find(instance.object);
        if (eligible && found != entries.end() && found->second.generation == instance.generation &&
            found->second.mesh == mesh.identity && found->second.basis == basis)
            return true;
        entries.erase(instance.object);
        if (!eligible || !cameraBackdrop(mesh, instance.transform, camera))
            return false;
        entries.emplace(instance.object, Entry{instance.generation, mesh.identity, basis});
        return true;
    }
    void prune() {
        std::erase_if(entries, [](const auto& item) { return !live.contains(item.first); });
    }
};
// The ray pass gets one camera-chosen light set for the whole frame: the layer under the eye gives the sun and
// ambient, and its three point lights that rank highest for the eye. Taken as is each frame, that set pops: a torch
// leaves the top three as the camera turns, the eye crosses into another layer or over a terrain hole and the whole
// frame loses its sun, ambient and every point light (docs/journal/2026-11-08/cave-lighting-texture-review.md).
// This keeps the set stable: a held light outranks a newcomer by kHold, lights fade in and out over kFadeCaptures,
// sun/ambient move toward a new layer's values over a few captures, and captures without any layer (a terrain hole,
// a gap between layers) keep the last lighting for up to kHoldMissing captures instead of dropping every ray shadow
// and the ambient occlusion. Past that the former no-lighting result returns, so a cave that really has no layer
// under it is not lit by the outdoor sun it was entered from.
class LightSelection {
public:
    struct Candidate {
        uint32_t key = 0; // the guest light record
        float score = 0;
        gsr::SceneLight light;
    };
    struct Environment {
        float ambient[3]{};
        bool hasSun = false;
        gsr::SceneLight sun;
    };
    static constexpr unsigned kSlots = 3;      // the ray shaders take four lights: the sun plus three point lights
    static constexpr float kHold = 1.5f;       // a newcomer must outrank a held light by this factor to replace it
    static constexpr float kFadeCaptures = 12; // ~0.2 s at 60 world frames per second
    static constexpr float kEnvironmentRate = .125f;
    static constexpr unsigned kHoldMissing = 90; // ~1.5 s

    void reset() {
        slots.clear();
        started = false;
        missing = 0;
        current = {};
    }
    // `environment` null: no layer is under the eye this capture; keep the previous lighting.
    void apply(const Environment* environment, std::vector<Candidate> candidates, gsr::SceneLighting& out) {
        if (!environment) {
            if (started && ++missing > kHoldMissing)
                reset();
            emit(out);
            return;
        }
        missing = 0;
        const bool first = !started;
        started = true;
        blend(*environment, first);
        for (auto& slot : slots)
            slot.present = false;
        std::vector<std::pair<float, size_t>> ranked;
        ranked.reserve(candidates.size());
        for (size_t i = 0; i < candidates.size(); ++i) {
            float score = candidates[i].score;
            for (auto& slot : slots)
                if (slot.key == candidates[i].key) {
                    slot.present = true;
                    slot.light = candidates[i].light; // a moving or flickering light keeps its latest values
                    if (slot.wanted)
                        score *= kHold;
                }
            ranked.emplace_back(score, i);
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<size_t> wanted;
        for (const auto& item : ranked) {
            if (wanted.size() >= kSlots)
                break;
            const Candidate& candidate = candidates[item.second];
            // A torch can register several identical lights at different addresses. Give the emitter one slot.
            if (std::none_of(wanted.begin(), wanted.end(), [&](size_t index) {
                    const auto& other = candidates[index];
                    return other.key == candidate.key || sameEmitter(other.light, candidate.light);
                }))
                wanted.push_back(item.second);
        }
        for (auto& slot : slots) {
            if (!slot.present) {
                const auto copy = std::find_if(wanted.begin(), wanted.end(), [&](size_t index) {
                    return sameEmitter(candidates[index].light, slot.light);
                });
                if (copy != wanted.end()) {
                    slot.key = candidates[*copy].key;
                    slot.present = true;
                }
            }
            slot.wanted = slot.present && std::any_of(wanted.begin(), wanted.end(),
                                                      [&](size_t index) { return candidates[index].key == slot.key; });
        }
        // A newcomer takes a slot only once a fading light has left it, so no more than kSlots ever reach the shader.
        for (size_t index : wanted) {
            if (slots.size() >= kSlots)
                break;
            const auto& c = candidates[index];
            if (std::none_of(slots.begin(), slots.end(), [&](const Slot& s) { return s.key == c.key; }))
                slots.push_back({c.key, first ? 1.f : 0.f, true, true, c.light});
        }
        for (auto& slot : slots)
            slot.weight = std::clamp(slot.weight + (slot.wanted ? 1.f : -1.f) / kFadeCaptures, 0.f, 1.f);
        std::erase_if(slots, [](const Slot& s) { return !s.wanted && s.weight <= 0; });
        emit(out);
    }

private:
    static bool sameEmitter(const gsr::SceneLight& a, const gsr::SceneLight& b) {
        return a.type == b.type && a.radiusSquared == b.radiusSquared && std::equal(a.vector, a.vector + 3, b.vector) &&
               std::equal(a.color, a.color + 3, b.color);
    }
    struct Slot {
        uint32_t key = 0;
        float weight = 0;
        bool wanted = false, present = false;
        gsr::SceneLight light;
    };
    std::vector<Slot> slots;
    bool started = false;
    unsigned missing = 0;
    Environment current;
    void blend(const Environment& target, bool first) {
        const float t = first ? 1.f : kEnvironmentRate;
        for (unsigned c = 0; c < 3; ++c)
            current.ambient[c] += (target.ambient[c] - current.ambient[c]) * t;
        if (target.hasSun) {
            if (!current.hasSun) { // fade a new sun in along its own direction
                current.sun = target.sun;
                for (float& channel : current.sun.color)
                    channel = first ? channel : 0.f;
                current.hasSun = true;
            }
            float length = 0;
            for (unsigned c = 0; c < 3; ++c) {
                current.sun.color[c] += (target.sun.color[c] - current.sun.color[c]) * t;
                current.sun.vector[c] += (target.sun.vector[c] - current.sun.vector[c]) * t;
                length += current.sun.vector[c] * current.sun.vector[c];
            }
            if (length > 1e-6f) {
                length = std::sqrt(length);
                for (float& v : current.sun.vector)
                    v /= length;
            } else {
                std::copy(target.sun.vector, target.sun.vector + 3, current.sun.vector);
            }
        } else if (current.hasSun) {
            float remaining = 0;
            for (float& channel : current.sun.color) {
                channel -= channel * t;
                remaining += channel;
            }
            if (first || remaining < 1e-3f)
                current.hasSun = false;
        }
    }
    void emit(gsr::SceneLighting& out) const {
        if (!started)
            return;
        std::copy(current.ambient, current.ambient + 3, out.ambient);
        if (current.hasSun)
            out.lights.push_back(current.sun);
        for (const auto& slot : slots) {
            if (slot.weight <= 0)
                continue;
            auto light = slot.light;
            for (float& channel : light.color)
                channel *= slot.weight;
            out.lights.push_back(light);
        }
    }
};

// The Rift Crystal pillar chamber and the two torch vestibules share one terrain layer.
// The layer sun is indoor fill here. The doorway torches should not compete with
// the pillar's own emitter or cast through the entire chamber via the native fill.
inline void applyRiftPillarLighting(const float (&eye)[3], LightSelection::Environment& lighting,
                                    std::vector<LightSelection::Candidate>& points) {
    constexpr float west = 153600, east = 159744, south = 135168, north = 145408;
    constexpr float low = 208900, high = 212500, doorway = 256;
    const float across = std::min(eye[0] - west, east - eye[0]) / 512.f;
    const float along = std::min(eye[2] - south, north - eye[2]) / 1536.f;
    const float room = std::min({across, along, 1.f});
    if (!(eye[1] >= low && eye[1] <= high && room > 0))
        return;
    if (lighting.hasSun) {
        for (unsigned c = 0; c < 3; ++c) {
            const float fill = lighting.sun.color[c] * room;
            lighting.ambient[c] += fill;
            lighting.sun.color[c] -= fill;
        }
        lighting.hasSun = room < 1;
    }
    std::erase_if(points, [&](LightSelection::Candidate& candidate) {
        const auto& p = candidate.light.vector;
        if (p[0] > west && p[0] < east && p[1] >= low && p[1] <= high && p[2] > south + doorway &&
            p[2] < north - doorway)
            return false;
        candidate.score *= 1 - room;
        for (float& channel : candidate.light.color)
            channel *= 1 - room;
        return room >= 1;
    });
}
// 12b640's resource buckets, 189b38/18bb90's model faces and 1ec160/1ec8f0's
// packed position selectors, zero-delimited strips and per-output-vertex UVs.
class Capture {
    Layout layout_;

    // What a pose-independent rebuild of a mesh needs: the vertex indices of every emitted triangle (in order), the
    // vertex count the positions must cover, and whether any triangle was dropped for a non-finite position.
    struct Corners {
        std::vector<std::array<uint16_t, 3>> indices;
        uint32_t vertices = 0;
        bool positionRejected = false;
    };
    struct PosedTemplate {
        std::shared_ptr<const gsr::SceneModelMesh> base;
        Corners corners;
        uint64_t source = 0;
        uint32_t untextured = 0;
        std::shared_ptr<const gsr::SceneModelTemplate> shared; // for poses alone, made by the first one
    };
    struct StaticMesh {
        std::shared_ptr<const gsr::SceneModelMesh> mesh;
        uint32_t untextured = 0;
    };
    struct LiveObject {
        uint32_t object = 0;
        uint64_t generation = 0;
        // Motion-only captures: where the object stood at capture `seen` (0 = not known), as a non-deforming
        // instance of this resource and LOD slot. Equal values in the next capture mean it can be left out.
        uint32_t seen = 0, resource = 0, slot = 0;
        float transform[12]{};
        float opacity = 0;
    };
    // One model source (resource, LOD slot, static or posed) and how its content check is going.
    struct SourceCheck {
        uint64_t full = 0;    // last full meshContentSignature
        uint64_t sampled = 0; // the sampled signature taken with it
        uint32_t stable = 0;  // consecutive full checks that returned `full`
    };
    static uint32_t countUntextured(const gsr::SceneModelMesh& mesh) {
        uint32_t count = 0;
        for (const auto& t : mesh.triangles)
            count += t.material == ~0u;
        return count;
    }
    // Full check of a source: always until it returned the same value kStableChecks times in a row, then when the
    // sampled signature changes and on every kFullCheckPeriod-th capture (spread by source so they do not all fall on
    // one frame). Returns the last full signature, i.e. exactly meshContentSignature() except that a small in-place
    // edit of a long-unchanged source array is seen up to kFullCheckPeriod - 1 captures late.
    static constexpr uint32_t kStableChecks = 4, kFullCheckPeriod = 16, kSampling = 8;
    uint64_t sourceSignature(const Reader& r, uint64_t sourceKey, uint32_t m, uint32_t slot, bool staticPositions) {
        if (!fast)
            return meshContentSignature(r, m, slot, staticPositions);
        auto& check = sourceChecks[sourceKey];
        const uint64_t sampled = meshContentSignature(r, m, slot, staticPositions, kSampling);
        if (check.stable >= kStableChecks && sampled == check.sampled &&
            (captures + uint32_t(sourceKey >> 7)) % kFullCheckPeriod != 0)
            return check.full;
        const uint64_t full = meshContentSignature(r, m, slot, staticPositions);
        check.stable = full == check.full && sampled == check.sampled ? check.stable + 1 : 0;
        check.full = full;
        check.sampled = sampled;
        return full;
    }
    // DRAKAN_SCENE_CAPTURE_PROFILE=1: EE time of the capture's parts, one [scene-capture] line every 256 captures.
    struct Profile {
        using Clock = std::chrono::steady_clock;
        enum Part { Lights, Textures, Resources, Live, Objects, Signature, Posed, Mesh, PosedFirst, Count };
        bool on = [] {
            const char* value = std::getenv("DRAKAN_SCENE_CAPTURE_PROFILE");
            return value && value[0] == '1';
        }();
        std::array<double, Count> ms{};
        uint64_t captures = 0, posed = 0, signatures = 0, posedFirst = 0; // posedFirst: posed with posedFused off
        Clock::time_point mark{};
        void begin() {
            if (on)
                mark = Clock::now();
        }
        void stage(Part part) { // the time since begin() or the previous stage()
            if (!on)
                return;
            const auto now = Clock::now();
            ms[part] += std::chrono::duration<double, std::milli>(now - mark).count();
            mark = now;
        }
        struct Inner { // a part nested in the object loop
            Profile& p;
            Part part;
            Clock::time_point start = p.on ? Clock::now() : Clock::time_point{};
            ~Inner() {
                if (p.on)
                    p.ms[part] += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            }
        };
        void report() {
            if (!on || ++captures % 256)
                return;
            static constexpr const char* names[] = {"lights",    "textures", "resources", "live",      "objects",
                                                    "signature", "posed",    "mesh",      "posedFirst"};
            std::fprintf(stderr, "[scene-capture] %llu captures, ms each:", (unsigned long long)captures);
            for (unsigned i = 0; i < Count; ++i)
                std::fprintf(stderr, " %s=%.4f", names[i], ms[i] / 256);
            // per posed character: microseconds in one pass (posedFused) and the first way
            std::fprintf(stderr, " posed=%.1f signatures=%.1f posed_us=%.2f posed_first_us=%.2f\n",
                         (posed + posedFirst) / 256.0, signatures / 256.0, posed ? ms[Posed] * 1000.0 / posed : 0.0,
                         posedFirst ? ms[PosedFirst] * 1000.0 / posedFirst : 0.0);
            ms = {};
            posed = signatures = posedFirst = 0;
        }
    } profile;
    std::vector<LiveObject> liveList;
    uint64_t liveListEpoch = ~0ull;
    std::unordered_map<uint64_t, SourceCheck> sourceChecks;
    uint32_t captures = 0;
    uint64_t captured = 0; // snapshots ever made (SceneModels::poses); reset() keeps it
    BackdropTracker backdrops;
    LightSelection lights;
    uint64_t level = ~0ull;
    unsigned ticks = 0;
    bool refreshing = false;
    uint32_t refreshCursor = 0, refreshPasses = 0;
    std::unordered_map<uint32_t, uint64_t> textureStamps; // by texture id
    std::vector<std::shared_ptr<const gsr::SceneModelTexture>> refreshNext;
    std::map<uint32_t, uint32_t> refreshIndices;
    std::vector<std::shared_ptr<const gsr::SceneModelTexture>> textures;
    std::map<uint32_t, uint32_t> textureIndices;
    std::unordered_map<uint64_t, StaticMesh> meshes;
    std::unordered_map<uint64_t, PosedTemplate> templates;
    // Static meshes mesh() rejected. Retried when the resident-texture refresh completes (a resource can finish loading
    // later), not on every frame: about 80 instances per capture on Surdana fail the same way every time.
    std::unordered_set<uint64_t> missing;
    std::shared_ptr<const gsr::SceneModelTexture> texture(const Reader& r, uint32_t id, uint32_t p) {
        const auto width = r.u(p + 0x24), height = r.u(p + 0x28), stride = r.u(p + 0x34), bits = r.u(p + 0x38),
                   source = r.u(p + 0x50), palette = r.u(p + 0x3c);
        if (!width || !height || width > 2048 || height > 2048 || !r.span(source, uint64_t(stride) * height))
            return {};
        if (bits != 8 && bits != 16 && bits != 24 && bits != 32)
            return {};
        uint32_t colors = 0, pal = 0, format = 0;
        if (bits == 8) {
            if (!r.span(palette, 16))
                return {};
            format = r.u(palette);
            colors = r.u(palette + 4);
            pal = r.u(palette + 8);
            if (!colors || colors > 256 || (format != 1 && format != 2) || !r.span(pal, colors * (format == 1 ? 4 : 2)))
                return {};
        }
        if (stride < uint64_t(width) * (bits / 8))
            return {};
        auto t = std::make_shared<gsr::SceneModelTexture>();
        t->nativeId = id;
        t->flags = r.u(p + 0x20);
        t->pixels.resize(128 * 128);
        for (unsigned y = 0; y < 128; ++y)
            for (unsigned x = 0; x < 128; ++x) {
                const auto a = source + std::min(height - 1, y * height / 128) * stride +
                               std::min(width - 1, x * width / 128) * (bits / 8);
                uint32_t pixel = 0;
                auto color16 = [](uint16_t c) {
                    return uint32_t((c & 31) << 3) | uint32_t(((c >> 5) & 31) << 3) << 8 |
                           uint32_t(((c >> 10) & 31) << 3) << 16 | uint32_t(c & 0x8000 ? 128 : 0) << 24;
                };
                if (bits == 8) {
                    unsigned index = r.ram[a];
                    // 1be468 -> 1e7d20 has already exchanged CLUT lanes 8/16
                    // for the GS upload. Undo that permutation for CPU sampling.
                    if (colors == 256)
                        index = (index & ~24u) | ((index & 8) << 1) | ((index & 16) >> 1);
                    if (index >= colors)
                        return {};
                    pixel = format == 1 ? r.u(pal + index * 4) : color16(r.h(pal + index * 2));
                } else if (bits == 16)
                    pixel = color16(r.h(a));
                else {
                    pixel = r.ram[a] | uint32_t(r.ram[a + 1]) << 8 | uint32_t(r.ram[a + 2]) << 16;
                    pixel |= uint32_t(bits == 32 ? r.ram[a + 3] : 128) << 24;
                }
                t->pixels[y * 128 + x] = pixel;
            }
        t->identity =
            drakan_object_motion::captureHashWide(14695981039346656037ull, t->pixels.data(), t->pixels.size() * 4);
        return t;
    }
    // What a motion-only capture looks at instead of sampling a resident texture again: where and what it is, its
    // palette and 64 texel words spread over the image. Object motion only reads the alpha of cut-out materials. Every
    // kFullTexturePass-th refresh pass samples all of them. 0: not readable.
    static constexpr uint32_t kFullTexturePass = 8;
    static uint64_t textureStamp(const Reader& r, uint32_t p) {
        const auto height = r.u(p + 0x28), stride = r.u(p + 0x34), bits = r.u(p + 0x38), source = r.u(p + 0x50),
                   palette = r.u(p + 0x3c);
        const uint64_t size = uint64_t(stride) * height;
        if (height > 2048 || size < 4 || !r.span(source, size))
            return 0;
        uint64_t hash = hashBytes(14695981039346656037ull, &p, sizeof(p));
        hash = hashBytes(hash, r.ram + p + 0x20, 0x34);
        if (bits == 8) {
            if (!r.span(palette, 16))
                return 0;
            const uint32_t colors = r.u(palette + 4), entries = r.u(palette + 8);
            const uint32_t bytes = colors * (r.u(palette) == 1 ? 4 : 2);
            if (colors > 256 || !r.span(entries, bytes))
                return 0;
            hash = hashBytes(hash, r.ram + palette, 16);
            hash = hashBytes(hash, r.ram + entries, bytes);
        }
        uint32_t texels[64];
        for (unsigned i = 0; i < 64; ++i)
            std::memcpy(&texels[i], r.ram + source + ((size - 4) * i / 63 & ~3ull), 4);
        hash = hashBytes(hash, texels, sizeof(texels));
        return hash ? hash : 1;
    }
    // Resumable texture refresh (see capture()). Builds refreshNext / refreshIndices from the resident resources in
    // id order, at most refreshBudget per call when `sliced`; the finished set replaces `textures` atomically.
    void refreshTextures(const Reader& r, bool sliced) {
        const auto begin = std::chrono::steady_clock::now();
        const auto resources = r.resources(r.layout.textureResources, r.layout.textureVtable);
        unsigned done = 0;
        if (!refreshCursor)
            ++refreshPasses;
        const bool stamped = motionOnly && fast && poseOnly && refreshPasses % kFullTexturePass != 0;
        for (auto it = resources.lower_bound(refreshCursor); it != resources.end(); ++it, ++done) {
            if (sliced && done && std::chrono::steady_clock::now() - begin > refreshBudget) {
                refreshCursor = it->first;
                return;
            }
            const auto& [id, p] = *it;
            auto previous = textureIndices.find(id);
            const bool known = previous != textureIndices.end() && previous->second < textures.size();
            std::shared_ptr<const gsr::SceneModelTexture> t;
            if (stamped) {
                const uint64_t stamp = textureStamp(r, p);
                auto& last = textureStamps[id];
                if (known && stamp && stamp == last)
                    t = textures[previous->second];
                last = stamp;
            }
            if (t || (t = texture(r, id, p))) {
                refreshIndices[id] = uint32_t(refreshNext.size());
                if (previous != textureIndices.end() && previous->second < textures.size() &&
                    textures[previous->second]->identity == t->identity &&
                    textures[previous->second]->nativeId == t->nativeId &&
                    textures[previous->second]->flags == t->flags &&
                    textures[previous->second]->roughness == t->roughness &&
                    textures[previous->second]->reflectance == t->reflectance)
                    t = textures[previous->second];
                refreshNext.push_back(t);
            }
        }
        auto& indices = refreshIndices;
        // 12ad60: the high word is the live database namespace, not a
        // fixed level number. Resolve its exact registered path.
        if (loadTexture && r.span(r.layout.databaseList, 12)) {
            std::map<uint32_t, std::string> paths;
            auto list = r.u(r.layout.databaseList), count = r.u(r.layout.databaseList + 8);
            if (count < 256 && r.span(list, count * 4))
                for (unsigned i = 0; i < count; ++i) {
                    auto db = r.u(list + i * 4);
                    if (!r.span(db, 260))
                        continue;
                    const char* s = reinterpret_cast<const char*>(r.ram + db + 4);
                    const auto end = std::find(s, s + 256, '\0');
                    if (end != s + 256)
                        paths[r.u(db)] = std::string(s, end) + ".TXD";
                }
            for (const auto& [modelId, m] :
                 r.resources(r.layout.modelResources, r.layout.modelVtable, r.layout.rigidModelVtable)) {
                auto library = r.u(m + 0x38), n = r.u(m + 0x40);
                if (n > 4096 || !r.span(library, uint64_t(n) * 4))
                    continue;
                for (unsigned i = 0; i < n && refreshNext.size() < 768; ++i) {
                    auto id = r.u(library + i * 4);
                    if (indices.contains(id))
                        continue;
                    auto path = paths.find(id >> 16);
                    if (path == paths.end())
                        continue;
                    if (auto t = loadTexture(id, path->second)) {
                        indices[id] = uint32_t(refreshNext.size());
                        refreshNext.push_back(std::move(t));
                    }
                }
            }
        }
        // Keep the previous order: textures that were in the set stay in their old relative order and new ones follow
        // in id order. In plain id order a newly resident texture with a lower id moved every later one to another
        // index, and the ray pass uploads a texture slot again whenever its occupant changes (155 to 199 textures in
        // one pass, a 17 to 27 ms spike while walking with modern water on). The set's content is the same either way.
        {
            std::vector<std::pair<uint64_t, uint32_t>> order; // (sort key, texture id)
            order.reserve(indices.size());
            for (const auto& [id, at] : indices) {
                const auto old = textureIndices.find(id);
                order.emplace_back(old != textureIndices.end() ? uint64_t(old->second) : (uint64_t(1) << 32) + at, id);
            }
            std::sort(order.begin(), order.end());
            std::vector<std::shared_ptr<const gsr::SceneModelTexture>> ordered;
            ordered.reserve(order.size());
            for (const auto& [key, id] : order) {
                const uint32_t at = indices[id];
                indices[id] = uint32_t(ordered.size());
                ordered.push_back(std::move(refreshNext[at]));
            }
            refreshNext = std::move(ordered);
        }
        if (indices != textureIndices) {
            meshes.clear();
            templates.clear();
        }
        missing.clear();
        textureIndices = std::move(indices);
        textures = std::move(refreshNext);
        refreshNext = {};
        refreshIndices = {};
        refreshing = false;
        refreshCursor = 0;
    }
    std::shared_ptr<const gsr::SceneModelMesh> mesh(const Reader& r, uint32_t m, uint32_t id, uint32_t positions = 0,
                                                    uint32_t slot = 0, Corners* corners = nullptr) {
        auto nv = r.u(m + 0x1c), nf = r.u(m + 0x20), fp = r.u(m + 0x28), uv = r.u(m + 0x30);
        uint32_t vertexStart = 0, faceStart = 0;
        if (r.u(m + 0x18) == r.layout.rigidModelVtable) {
            if (!r.span(m, 0xc8) || slot >= r.u(m + 0xc4) || r.u(m + 0xc4) > 64 ||
                !r.span(r.u(m + 0xbc), uint64_t(r.u(m + 0xc4)) * 16))
                return {};
            const auto descriptor = r.u(r.u(m + 0xbc) + slot * 16 + 4);
            if (!r.span(descriptor, 24))
                return {};
            vertexStart = r.u(descriptor + 8);
            faceStart = r.u(descriptor + 16);
            auto vertices = r.u(descriptor + 12), faces = r.u(descriptor + 20);
            if (vertexStart > nv || vertices > nv - vertexStart || faceStart > nf || faces > nf - faceStart)
                return {};
            nv = vertices;
            nf = faces;
            fp += faceStart * 12;
            if (uv)
                uv += faceStart * 32;
        }
        if (!positions)
            positions = r.u(m + 0x24) + vertexStart * 12;
        if (!nv || nv > 65535 || !nf || nf > 100000 || !r.span(positions, uint64_t(nv) * 12) ||
            !r.span(fp, uint64_t(nf) * 12))
            return {};
        const uint32_t library = r.u(m + 0x38), materialCount = r.u(m + 0x40);
        if (materialCount > 4096 || !r.span(library, uint64_t(materialCount) * 4))
            return {};
        auto out = std::make_shared<gsr::SceneModelMesh>();
        if (corners)
            corners->vertices = nv;
        out->nativeId = id;
        out->topology = hashBytes(14695981039346656037ull, &id, sizeof(id));
        struct Face {
            uint16_t v[4];
            uint16_t material, flags;
        };
        std::vector<Face> faces(nf);
        std::memcpy(faces.data(), r.ram + fp, nf * 12);
        std::unordered_map<uint64_t, uint32_t> originals;
        originals.reserve(size_t(nf) * 2);
        std::unordered_set<uint64_t> emitted;
        emitted.reserve(size_t(nf) * 2);
        std::vector<unsigned> covered(nf);
        for (uint32_t f = 0; f < nf; ++f) {
            const auto& a = faces[f];
            const unsigned n = (a.flags & 4) ? 4 : 3;
            bool valid = a.material < materialCount;
            for (unsigned i = 0; i < n; ++i)
                valid &= a.v[i] < nv;
            if (!valid)
                continue;
            for (unsigned i = 0; i < n; ++i)
                for (unsigned j = i + 1; j < n; ++j)
                    for (unsigned k = j + 1; k < n; ++k)
                        originals[key(a.material, {a.v[i], a.v[j], a.v[k]})] = f;
        }
        auto emit = [&](unsigned mat, std::array<uint16_t, 3> indices, const float tex[3][2]) {
            const auto k = key(mat, indices);
            const auto found = originals.find(k);
            if (found == originals.end() || !emitted.insert(k).second)
                return;
            gsr::SceneModelTriangle t;
            const uint32_t textureId = r.u(library + mat * 4);
            if (auto it = textureIndices.find(textureId); it != textureIndices.end())
                t.material = it->second;
            for (unsigned j = 0; j < 3; ++j)
                for (unsigned c = 0; c < 3; ++c) {
                    const auto v = r.f(positions + indices[j] * 12 + c * 4);
                    if (!std::isfinite(v) || std::abs(v) > 1e7) {
                        if (corners)
                            corners->positionRejected = true;
                        return;
                    }
                    t.position[j][c] = v;
                }
            for (unsigned j = 0; j < 3; ++j)
                for (unsigned c = 0; c < 2; ++c) {
                    if (!std::isfinite(tex[j][c]) || std::abs(tex[j][c]) > 1e5)
                        return;
                    t.uv[j][c] = tex[j][c];
                }
            out->topology = hashBytes(out->topology, indices.data(), sizeof(uint16_t) * 3);
            out->topology = hashBytes(out->topology, &textureId, sizeof(textureId));
            out->topology = hashBytes(out->topology, tex, sizeof(float) * 6);
            out->triangles.push_back(t);
            if (corners)
                corners->indices.push_back(indices);
            ++covered[found->second];
        };
        const auto slots = r.u(m + 0xa8);
        const auto prepared = r.span(slots, 4) ? r.u(slots) + slot * 40 : 0;
        if (r.span(prepared, 40)) {
            const auto parts = r.u(prepared + 16), count = r.u(prepared + 12), table = r.u(prepared + 8),
                       groups = r.u(prepared + 4);
            if (count <= 4096 && r.span(parts, uint64_t(count) * 48) && groups <= 256 &&
                r.span(table, uint64_t(groups) * 4)) {
                std::array<int, 256> mapping;
                mapping.fill(-1);
                for (unsigned i = 0; i < count; ++i) {
                    const auto p = parts + i * 48, mat = r.u(p), ng = r.u(p + 8), selectors = r.u(p + 12),
                               n = r.u(p + 16), order = r.u(p + 20), tex = r.u(p + 28);
                    if (mat >= materialCount || ng > 256 || !r.span(selectors, ng * 2) || n > 1048576 ||
                        !r.span(order, n) || !r.span(tex, uint64_t(n) * 8))
                        continue;
                    bool valid = true;
                    for (unsigned g = 0; g < ng; ++g) {
                        unsigned group = r.ram[selectors + g * 2], dest = r.ram[selectors + g * 2 + 1];
                        if (group >= groups) {
                            valid = false;
                            break;
                        }
                        auto start = r.h(table + group * 4), length = r.h(table + group * 4 + 2);
                        if (unsigned(start) + length > nv || dest + length > 256) {
                            valid = false;
                            break;
                        }
                        for (unsigned v = 0; v < length; ++v)
                            mapping[dest + v] = start + v;
                    }
                    if (!valid)
                        continue;
                    std::array<uint16_t, 3> inds{};
                    float st[3][2]{};
                    unsigned run = 0;
                    for (unsigned j = 0; j < n; ++j) {
                        auto value = r.ram[order + j];
                        if (!value || mapping[value - 1] < 0) {
                            run = 0;
                            continue;
                        }
                        inds[0] = inds[1];
                        inds[1] = inds[2];
                        inds[2] = uint16_t(mapping[value - 1]);
                        std::memcpy(st[0], st[1], 8);
                        std::memcpy(st[1], st[2], 8);
                        std::memcpy(st[2], r.ram + tex + j * 8, 8);
                        if (++run >= 3 && inds[0] != inds[1] && inds[0] != inds[2] && inds[1] != inds[2])
                            emit(mat, inds, st);
                    }
                }
            }
        }
        // CPU path retains four S values then four T values for each face.
        const bool cpuUV = r.span(uv, uint64_t(nf) * 32);
        for (unsigned f = 0; f < nf; ++f)
            if (!covered[f]) {
                const auto& a = faces[f];
                unsigned n = (a.flags & 4) ? 4 : 3;
                for (unsigned j = 1; j + 1 < n; ++j) {
                    std::array<uint16_t, 3> inds{a.v[0], a.v[j], a.v[j + 1]};
                    float st[3][2]{};
                    unsigned corners[3] = {0, j, j + 1};
                    if (cpuUV)
                        for (unsigned v = 0; v < 3; ++v) {
                            st[v][0] = r.f(uv + f * 32 + corners[v] * 4);
                            st[v][1] = r.f(uv + f * 32 + 16 + corners[v] * 4);
                        }
                    const auto before = out->triangles.size();
                    emit(a.material, inds, st);
                    if (!cpuUV && out->triangles.size() != before)
                        out->triangles.back().material = ~0u;
                }
            }
        uint64_t hash = hashBytes(14695981039346656037ull, &id, 4);
        out->identity = hashBytes(hash, out->triangles.data(), out->triangles.size() * sizeof(gsr::SceneModelTriangle));
        return out;
    }

    // Posed (skinned / animated) instances change positions every frame but never their triangles, indices, materials
    // or UVs: the first build per (resource, LOD slot) records the vertex indices and later poses only re-read
    // positions. Any pose the template cannot represent exactly (a position out of range, a triangle the first pose
    // dropped) takes the full build, so the result is always what mesh() would produce.
    std::shared_ptr<const gsr::SceneModelMesh> posedMesh(const Reader& r, uint32_t m, uint32_t id, uint32_t positions,
                                                         uint32_t slot, uint64_t templateKey, uint64_t source,
                                                         uint64_t poseKey, uint32_t& untextured) {
        if (auto found = templates.find(templateKey); found != templates.end() && found->second.source == source) {
            auto& t = found->second;
            if (r.span(positions, uint64_t(t.corners.vertices) * 12)) {
                if (motionOnly && fast && poseOnly)
                    if (auto alone = poseAlone(r, t, positions, id, poseKey)) {
                        untextured = t.untextured;
                        return alone;
                    }
                auto out = std::make_shared<gsr::SceneModelMesh>();
                out->nativeId = t.base->nativeId;
                out->topology = t.base->topology;
                out->triangles = t.base->triangles;
                if (posedFused) {
                    const bool valid = posePositions(r, t, positions, id, *out);
                    if (posedVerify) {
                        gsr::SceneModelMesh reference = *out;
                        reference.triangles = t.base->triangles;
                        const bool referenceValid = posePositionsReference(r, t, positions, id, reference);
                        ++posedVerifyChecked;
                        posedVerifyDiffer +=
                            !(valid == referenceValid &&
                              (!valid || (reference.identity == out->identity &&
                                          std::memcmp(reference.triangles.data(), out->triangles.data(),
                                                      out->triangles.size() * sizeof(gsr::SceneModelTriangle)) == 0)));
                    }
                    if (valid) {
                        untextured = t.untextured;
                        return out;
                    }
                } else if (posePositionsReference(r, t, positions, id, *out)) {
                    untextured = t.untextured; // a pose changes positions only
                    return out;
                }
            }
        }
        Corners corners;
        auto out = mesh(r, m, id, positions, slot, &corners);
        untextured = out ? countUntextured(*out) : 0;
        if (out && !corners.positionRejected && out->triangles.size() == corners.indices.size())
            templates[templateKey] = PosedTemplate{out, std::move(corners), source, untextured, {}};
        else
            templates.erase(templateKey);
        return out;
    }
    // A pose for object motion only: the vertices as they are in guest memory, without gathering them into triangles
    // (the renderer's thread that prepares the motion does that). Null when a position is out of range: posePositions
    // then decides, which looks at the vertices that triangles use. The identity is the caller's hash of the source
    // and the same vertices; within one level it is only compared with that of the object's previous pose.
    std::shared_ptr<const gsr::SceneModelMesh> poseAlone(const Reader& r, PosedTemplate& t, uint32_t positions,
                                                         uint32_t id, uint64_t poseKey) {
        if (!t.shared) {
            auto shared = std::make_shared<gsr::SceneModelTemplate>();
            shared->mesh = t.base;
            shared->corners = t.corners.indices;
            t.shared = std::move(shared);
        }
        auto out = std::make_shared<gsr::SceneModelMesh>();
        const size_t values = size_t(t.corners.vertices) * 3;
        const auto* const from = reinterpret_cast<const float*>(r.ram + positions);
        out->pose.assign(from, from + values);
        uint32_t inRange = 1;
        for (const float v : out->pose)
            inRange &= uint32_t(std::abs(v) <= 1e7f);
        if (!inRange)
            return {};
        out->nativeId = t.base->nativeId;
        out->topology = t.base->topology;
        out->identity = poseKey;
        out->posed = t.shared;
        if (posedVerify) {
            gsr::SceneModelMesh reference;
            reference.triangles = t.base->triangles;
            ++posedVerifyChecked;
            bool same = posePositionsReference(r, t, positions, id, reference) &&
                        reference.triangles.size() == out->triangleCount();
            for (size_t n = 0; same && n < reference.triangles.size(); ++n) {
                gsr::SceneModelTriangle put = out->surface(n);
                for (unsigned c = 0; c < 3; ++c)
                    std::memcpy(put.position[c], out->position(n, c), 12);
                same = !std::memcmp(&put, &reference.triangles[n], sizeof(put));
            }
            posedVerifyDiffer += !same;
        }
        return out;
    }
    // The first implementation of a pose from its template: corner by corner, leaving at the first position out of
    // range, then the identity over the finished triangles. `out` holds the template's triangles.
    static bool posePositionsReference(const Reader& r, const PosedTemplate& t, uint32_t positions, uint32_t id,
                                       gsr::SceneModelMesh& out) {
        bool valid = true;
        for (size_t i = 0; valid && i < out.triangles.size(); ++i) {
            auto& triangle = out.triangles[i];
            for (unsigned j = 0; valid && j < 3; ++j) {
                const uint32_t at = positions + t.corners.indices[i][j] * 12u;
                for (unsigned c = 0; c < 3; ++c) {
                    const float v = r.f(at + c * 4);
                    if (!std::isfinite(v) || std::abs(v) > 1e7) {
                        valid = false;
                        break;
                    }
                    triangle.position[j][c] = v;
                }
            }
        }
        if (valid)
            out.identity = hashBytes(hashBytes(14695981039346656037ull, &id, 4), out.triangles.data(),
                                     out.triangles.size() * sizeof(gsr::SceneModelTriangle));
        return valid;
    }
    // The same in one pass without branches (DRAKAN_SCENE_POSED_FUSED, default on): each triangle's corners are
    // gathered and range-checked (|v| <= 1e7 is false for NaN and both infinities: the test above) and its 64 bytes go
    // into the identity hash while they are in cache (captureHashWide in streaming form, the same value). The pose is
    // decided after the loop; a rejected one leaves `out` to be thrown away, as before.
    static bool posePositions(const Reader& r, const PosedTemplate& t, uint32_t positions, uint32_t id,
                              gsr::SceneModelMesh& out) {
        static_assert(sizeof(gsr::SceneModelTriangle) == 64, "two hash blocks per triangle");
        drakan_object_motion::WideHash hash(hashBytes(14695981039346656037ull, &id, 4));
        const uint8_t* const base = r.ram + positions;
        const auto* indices = t.corners.indices.data();
        uint32_t inRange = 1;
        const size_t count = out.triangles.size();
        auto* triangles = out.triangles.data();
        for (size_t i = 0; i < count; ++i) {
            auto& triangle = triangles[i];
            for (unsigned j = 0; j < 3; ++j) {
                float p[3];
                std::memcpy(p, base + indices[i][j] * 12u, 12);
                for (unsigned c = 0; c < 3; ++c) {
                    inRange &= uint32_t(std::abs(p[c]) <= 1e7f);
                    triangle.position[j][c] = p[c];
                }
            }
            hash.block(&triangle);
            hash.block(reinterpret_cast<const uint8_t*>(&triangle) + 32);
        }
        if (!inRange)
            return false;
        out.identity = hash.finish(nullptr, 0, count * sizeof(gsr::SceneModelTriangle));
        return true;
    }

public:
    explicit Capture(Layout layout = {}) : layout_(layout) {}

    using TextureLoader = std::function<std::shared_ptr<const gsr::SceneModelTexture>(uint32_t, const std::string&)>;
    TextureLoader loadTexture;
    // CPU time one capture may spend on the resident-texture refresh (tests set it very large for a synchronous pass).
    std::chrono::microseconds refreshBudget{250};
    // false = the per-capture work of the first implementation (DRAKAN_SCENE_CAPTURE_FAST=0); the snapshots are the
    // same either way, apart from the delay documented at sourceSignature().
    bool fast = captureFastDefault();
    // The snapshot only feeds object motion (gsr::sceneModelsMotionOnly, set by the caller before each capture):
    // instances that do not deform and stand where they stood in the previous capture are left out, before their
    // source is checked or their mesh looked up; one that starts to move brings its previous transform along
    // (SceneModelInstance::hasPreviousTransform). Needs `fast` (the flat live list carries the state).
    bool motionOnly = false;
    // A posed character's positions from its template in one pass (posePositions; DRAKAN_SCENE_POSED_FUSED=0 = the
    // first implementation). The caller may switch it before each capture (GSR_DLSS_CANYON_TOGGLE).
    bool posedFused = posedFusedDefault();
    // In motion-only snapshots a character is its vertices and a reference to its triangles (poseAlone;
    // DRAKAN_SCENE_POSE_ONLY=0 = always the triangles). The caller may switch it before each capture.
    bool poseOnly = poseOnlyDefault();
    static bool poseOnlyDefault() {
        static const bool on = [] {
            const char* value = std::getenv("DRAKAN_SCENE_POSE_ONLY");
            return !(value && value[0] == '0');
        }();
        return on;
    }
    // DRAKAN_SCENE_POSED_VERIFY=1: every fused pose is built the first way too and its triangles, identity and
    // acceptance compared; a [scene-posed] line every 256 captures.
    bool posedVerify = [] {
        const char* value = std::getenv("DRAKAN_SCENE_POSED_VERIFY");
        return value && value[0] == '1';
    }();
    uint64_t posedVerifyChecked = 0, posedVerifyDiffer = 0;
    static bool posedFusedDefault() {
        static const bool on = [] {
            const char* value = std::getenv("DRAKAN_SCENE_POSED_FUSED");
            return !(value && value[0] == '0');
        }();
        return on;
    }
    void reset() {
        level = ~0ull;
        ticks = 0;
        sourceChecks.clear();
        liveList.clear();
        liveListEpoch = ~0ull;
        lights.reset();
        backdrops.clear();
        meshes.clear();
        templates.clear();
        missing.clear();
        textures.clear();
        textureIndices.clear();
        textureStamps.clear();
        refreshing = false;
        refreshNext.clear();
        refreshIndices.clear();
        live.clear();
        generations.clear();
        described.clear();
        ++liveEpoch;
    }
    std::shared_ptr<gsr::SceneModels> capture(const uint8_t* ram, uint32_t bytes, uint64_t scene,
                                              bool includeSkyForComparison = false, bool riftCrystal = false) {
        auto out = std::make_shared<gsr::SceneModels>();
        out->level = scene;
        out->poses = ++captured;
        described.clear(); // refilled in the order of the live list, which is sorted by address
        Reader r{ram, bytes, layout_};
        profile.begin();
        if (!r.span(r.layout.modelResources, 0x220))
            return out;
        if (level != scene)
            lights.reset();
        // 185db0 -> 1c4148 transforms the shared scratch light set into
        // object space. Read the native WORLD-space layer source instead.
        LightSelection::Environment environment;
        std::vector<LightSelection::Candidate> local;
        uint32_t selected = 0;
        if (r.span(r.layout.terrain, 0x14) && r.span(r.layout.cameraPosition, 12)) {
            const auto base = r.u(r.layout.terrain + 8), count = r.u(r.layout.terrain + 0x10);
            float eye[3]{};
            for (unsigned c = 0; c < 3; ++c)
                eye[c] = r.f(r.layout.cameraPosition + c * 4);
            float closest = 1e30f;
            if (count <= 4096 && r.span(base, uint64_t(count) * 0x164))
                for (unsigned i = 0; i < count; ++i) {
                    auto a = base + i * 0x164;
                    auto w = r.u(a + 0x1c), h = r.u(a + 0x20), flags = r.u(a + 0x50), heights = r.u(a + 0x28);
                    if (r.u(a + 0x4c) != 0 || flags & 1 || !w || !h || w > 512 || h > 512)
                        continue;
                    float x = (eye[0] - r.f(a + 8)) / 2048.f, z = (eye[2] - r.f(a + 16)) / 2048.f;
                    if (!std::isfinite(x) || !std::isfinite(z) || x < 0 || z < 0 || x >= w || z >= h)
                        continue;
                    float ground;
                    if (!layerGround(r, a, x, z, ground))
                        continue;
                    float distance = eye[1] - ground;
                    if (distance >= -512 && distance < closest) {
                        closest = distance;
                        selected = a;
                    }
                }
            if (selected) {
                gsr::SceneLight& sun = environment.sun;
                bool valid = true;
                for (unsigned c = 0; c < 3; ++c) {
                    sun.vector[c] = r.f(selected + 0x124 + c * 4);
                    sun.color[c] = r.f(selected + 0x130 + c * 4);
                    environment.ambient[c] = r.f(selected + 0x13c + c * 4);
                    valid &= std::isfinite(sun.vector[c]) && std::isfinite(sun.color[c]) && sun.color[c] >= 0 &&
                             sun.color[c] <= 16 && std::isfinite(environment.ambient[c]) &&
                             environment.ambient[c] >= 0 && environment.ambient[c] <= 16;
                }
                const float n =
                    sun.vector[0] * sun.vector[0] + sun.vector[1] * sun.vector[1] + sun.vector[2] * sun.vector[2];
                environment.hasSun = valid && n > .5f && n < 1.5f;
                if (!valid) // the former path still applied finite ambient channels; keep only those
                    for (float& channel : environment.ambient)
                        channel = std::isfinite(channel) ? std::clamp(channel, 0.f, 16.f) : 0.f;
                const auto list = r.u(selected + 0x5c), count = r.u(selected + 0x64);
                if (count <= 4096 && r.span(list, uint64_t(count) * 4))
                    for (unsigned i = 0; i < count; ++i) {
                        auto p = r.u(list + i * 4);
                        if (!r.span(p, 28))
                            continue;
                        gsr::SceneLight light;
                        light.type = gsr::SceneLight::Point;
                        const auto radius = r.f(p + 12);
                        if (!std::isfinite(radius) || radius <= 0 || radius > 1e7)
                            continue;
                        light.radiusSquared = radius * radius;
                        bool finite = true;
                        float distance = 1, brightness = 0;
                        for (unsigned c = 0; c < 3; ++c) {
                            light.vector[c] = r.f(p + 16 + c * 4);
                            light.color[c] = r.f(p + c * 4);
                            finite &= std::isfinite(light.vector[c]) && std::isfinite(light.color[c]) &&
                                      light.color[c] >= 0 && light.color[c] <= 16;
                            distance += (light.vector[c] - eye[c]) * (light.vector[c] - eye[c]);
                            brightness += light.color[c];
                        }
                        if (finite)
                            local.push_back({p, brightness * light.radiusSquared / distance, light});
                    }
                if (riftCrystal)
                    applyRiftPillarLighting(eye, environment, local);
            }
        }
        lights.apply(selected ? &environment : nullptr, std::move(local), out->lighting);
        profile.stage(Profile::Lights);
        if (level != scene) {
            reset();
            level = scene;
            for (uint32_t p = 0x100000; p + 0x120 <= bytes; p += 4)
                if (r.u(p) == r.layout.objectVtable) {
                    live.insert(p);
                    generations[p] = ++nextGeneration;
                }
            ++liveEpoch;
        }
        if (textures.empty()) {
            refreshing = true;
            refreshCursor = 0;
            refreshNext.clear();
            refreshIndices.clear();
            refreshTextures(r, false);
        } else if (refreshing || (++ticks % 32) == 0) {
            // The resident textures are rebuilt in slices of a few hundred microseconds: one pass over every resource
            // (a 128x128 sample and hash each) took ~11 ms on the EE thread, a visible hitch every 32nd frame.
            if (!refreshing) {
                refreshing = true;
                refreshCursor = 0;
                refreshNext.clear();
                refreshIndices.clear();
            }
            refreshTextures(r, true);
        }
        out->textures = textures;
        profile.stage(Profile::Textures);
        auto resources = r.resources(r.layout.modelResources, r.layout.modelVtable, r.layout.rigidModelVtable);
        profile.stage(Profile::Resources);
        std::unordered_map<uint64_t, uint32_t> used;
        used.reserve(256);
        std::unordered_map<uint64_t, uint64_t> sourceSignatures;
        sourceSignatures.reserve(resources.size());
        backdrops.prune();
        ++captures;
        const bool leaveOutStill = motionOnly && fast;
        out->motionOnly = leaveOutStill;
        if (!fast || liveListEpoch != liveEpoch || liveList.size() != live.size()) {
            // Objects that stay alive keep where they stood (the list is sorted by address, like `live`).
            std::vector<LiveObject> old;
            if (leaveOutStill)
                old.swap(liveList);
            liveList.clear();
            liveList.reserve(live.size());
            size_t cursor = 0;
            for (auto object : live) {
                LiveObject entry;
                entry.object = object;
                entry.generation = generations[object];
                while (cursor < old.size() && old[cursor].object < object)
                    ++cursor;
                if (cursor < old.size() && old[cursor].object == object && old[cursor].generation == entry.generation)
                    entry = old[cursor];
                liveList.push_back(entry);
            }
            liveListEpoch = liveEpoch;
        }
        profile.stage(Profile::Live);
        // Object-to-world, determinant and opacity of an instance: 0 = invalid (rejected), 1 = drawn, 2 = invisible.
        const auto placement = [&r](uint32_t object, gsr::SceneModelInstance& instance) {
            bool valid = true;
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned col = 0; col < 3; ++col) {
                    float v = r.f(object + 0x20 + (row * 3 + col) * 4);
                    valid &= std::isfinite(v) && std::abs(v) < 10000;
                    instance.transform[row * 4 + col] = v;
                }
                float v = r.f(object + 0x14 + row * 4);
                valid &= std::isfinite(v) && std::abs(v) < 1e8;
                instance.transform[row * 4 + 3] = v;
            }
            const auto* t = instance.transform;
            const float det = t[0] * (t[5] * t[10] - t[6] * t[9]) - t[1] * (t[4] * t[10] - t[6] * t[8]) +
                              t[2] * (t[4] * t[9] - t[5] * t[8]);
            instance.opacity = r.f(object + 0x114);
            if (!valid || !std::isfinite(det) || std::abs(det) < 1e-12 || !std::isfinite(instance.opacity))
                return 0;
            instance.opacity = std::clamp(instance.opacity, 0.f, 1.f);
            return instance.opacity <= 0 ? 2 : 1;
        };
        for (auto& state : liveList) {
            const uint32_t object = state.object;
            const uint64_t generation = state.generation;
            // Whatever ends this iteration early: the object is not known to stand anywhere unless set below.
            const uint32_t seenBefore = state.seen;
            state.seen = 0;
            if (drakan_local_character::g_view.hiddenModel(object))
                continue;
            if (out->instances.size() >= 16384)
                break;
            if (!r.span(object, 0x120) || r.u(object) != r.layout.objectVtable)
                continue;
            // 15f7c8 tests object+4 bit 0 before entering 18b0c8's
            // distance/frustum path. Keep semantic visibility, bypass only
            // camera culling: hidden trigger/helper boxes are not reflectors.
            if (!(r.u(object + 4) & 1))
                continue;
            // RFL 0x1a is the native sky behaviour, including camera-following planet billboards. Those open
            // quads do not satisfy cameraShell's enclosing-volume test, but must not cast shadows on cliffs or
            // appear as nearby physical reflectors. Use ownership, not resource IDs, size or camera proximity.
            if (!includeSkyForComparison && r.resourceClass(object, r.layout.objectResources) == 0x1001a)
                continue;
            auto it = resources.find(r.u(object + 8));
            if (it == resources.end())
                continue;
            uint32_t positions = 0, slot = 0;
            uint64_t cacheKey = uint64_t(it->first) << 32 | it->second;
            uint64_t templateKey = 0;
            if (r.u(object + 0x50)) {
                const auto controller = r.u(object + 0x50);
                if (!r.span(controller, 0x12c) || r.u(controller + 0xd4) != object) {
                    ++out->rejectedInstances;
                    continue;
                }
                slot = r.u(controller + 0x10);
                uint32_t vertexCount = r.u(it->second + 0x1c);
                if (r.u(it->second + 0x18) == r.layout.rigidModelVtable) {
                    const auto count = r.u(it->second + 0xc4), lods = r.u(it->second + 0xbc);
                    if (count > 64 || slot >= count || !r.span(lods, uint64_t(count) * 16)) {
                        ++out->rejectedInstances;
                        continue;
                    }
                    auto d = r.u(lods + slot * 16 + 4);
                    if (!r.span(d, 24)) {
                        ++out->rejectedInstances;
                        continue;
                    }
                    vertexCount = r.u(d + 12);
                }
                cacheKey = hashBytes(cacheKey, &slot, 4);
                templateKey = cacheKey;
                if (r.u(controller + 8) & 0x100000) {
                    auto pose = drakan_object_motion::provenPoseSource(ram, bytes, object, r.layout.poseUpdate);
                    if (!pose.address || pose.count != vertexCount) {
                        ++out->rejectedInstances;
                        continue;
                    }
                    positions = pose.address;
                    cacheKey = hashBytes(cacheKey, ram + positions, pose.count * 12);
                } else if (!(r.u(controller + 8) & 8)) {
                    // 106aa8/1165b0: only an explicitly non-deforming
                    // controller may use source vertices without a pose.
                    ++out->rejectedInstances;
                    continue;
                }
            }
            gsr::SceneModelInstance instance;
            instance.object = object;
            instance.generation = generation;
            const int placed = placement(object, instance);
            if (leaveOutStill && !positions && placed == 1) {
                const bool stoodBefore =
                    seenBefore && seenBefore + 1 == captures && state.resource == it->second && state.slot == slot;
                const bool still = stoodBefore && state.opacity == instance.opacity &&
                                   std::memcmp(state.transform, instance.transform, sizeof(state.transform)) == 0;
                if (stoodBefore && !still) {
                    instance.hasPreviousTransform = true;
                    std::memcpy(instance.previousTransform, state.transform, sizeof(state.transform));
                    instance.previousOpacity = state.opacity;
                }
                state.seen = captures;
                state.resource = it->second;
                state.slot = slot;
                std::memcpy(state.transform, instance.transform, sizeof(state.transform));
                state.opacity = instance.opacity;
                if (still) {
                    ++out->unchangedInstances;
                    if (instance.opacity >= .999f)
                        described.push_back(object);
                    continue;
                }
            }
            uint64_t sourceKey = templateKey ? templateKey : cacheKey;
            const bool staticPositions = positions == 0;
            sourceKey = hashBytes(sourceKey, &staticPositions, sizeof(staticPositions));
            auto [source, inserted] = sourceSignatures.try_emplace(sourceKey, 0);
            if (inserted) {
                Profile::Inner timed{profile, Profile::Signature};
                ++profile.signatures;
                source->second = sourceSignature(r, sourceKey, it->second, slot, staticPositions);
            }
            if (!source->second) {
                ++out->rejectedInstances;
                continue;
            }
            cacheKey = hashBytes(cacheKey, &source->second, sizeof(source->second));
            std::shared_ptr<const gsr::SceneModelMesh> geometry;
            uint32_t untextured = 0;
            if (positions) {
                Profile::Inner timed{profile, posedFused ? Profile::Posed : Profile::PosedFirst};
                ++(posedFused ? profile.posed : profile.posedFirst);
                geometry = posedMesh(r, it->second, it->first, positions, slot, templateKey, source->second, cacheKey,
                                     untextured);
            } else if (auto found = meshes.find(cacheKey); found != meshes.end()) {
                geometry = found->second.mesh;
                untextured = found->second.untextured;
            } else if (!missing.contains(cacheKey)) {
                Profile::Inner timed{profile, Profile::Mesh};
                geometry = mesh(r, it->second, it->first, positions, slot);
                if (geometry) {
                    untextured = countUntextured(*geometry);
                    meshes[cacheKey] = StaticMesh{geometry, untextured};
                } else
                    missing.insert(cacheKey);
            }
            if (!geometry || !geometry->triangleCount()) {
                ++out->rejectedInstances;
                continue;
            }
            if (placed == 0) {
                ++out->rejectedInstances;
                continue;
            }
            if (placed == 2)
                continue;
            if (r.span(r.layout.cameraPosition, 12)) {
                const float camera[]{r.f(r.layout.cameraPosition), r.f(r.layout.cameraPosition + 4),
                                     r.f(r.layout.cameraPosition + 8)};
                if (backdrops.exclude(*geometry, instance, camera, !r.u(object + 0x50) && (r.u(object + 4) & 0x1000)))
                    continue;
            }
            if (auto found = used.find(cacheKey); found != used.end())
                instance.mesh = found->second;
            else {
                instance.mesh = uint32_t(out->meshes.size());
                used[cacheKey] = instance.mesh;
                out->meshes.push_back(geometry);
                out->untexturedTriangles += fast ? untextured : countUntextured(*geometry);
            }
            out->instances.push_back(instance);
            if (instance.opacity >= .999f) // the renderer takes no motion from see-through ones
                described.push_back(object);
        }
        profile.stage(Profile::Objects); // includes signature, posed and mesh
        profile.report();
        if (posedVerify && captures % 256 == 0)
            std::fprintf(stderr, "[scene-posed] %u captures: fused poses checked %llu, differ %llu\n", captures,
                         (unsigned long long)posedVerifyChecked, (unsigned long long)posedVerifyDiffer);
        return out;
    }
};
} // namespace drakan_scene_models
