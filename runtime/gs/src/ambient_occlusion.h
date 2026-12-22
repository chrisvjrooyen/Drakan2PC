#pragma once
#include "gsr/gsr.h"
#include "gsr/scene_guide_camera.h"

#include <cmath>
#include <cstdio>

namespace gsr::ambient_occlusion {

struct Constants {
    uint32_t width, height, mode, pad;
    float centreX, centreY, focalX, focalY;
    float farDepth, nearSpan, maxRadiusX, maxRadiusY;
};

inline void noteApplied(AmbientOcclusion& previous, AmbientOcclusion mode, const Constants& k) {
    if (previous == mode)
        return;
    previous = mode;
    std::fprintf(stderr, "[ambient-occlusion] %s world pass %ux%u\n", mode == AmbientOcclusion::Ssao ? "SSAO" : "HBAO",
                 k.width, k.height);
}

inline bool setup(Constants& k, AmbientOcclusion mode, const SceneGuideCamera& camera, const float* xy, float zmax,
                  uint32_t width, uint32_t height, float jitterX, float jitterY) {
    if (!camera.frameWidth || !camera.frameHeight || !width || !height || zmax <= 0 ||
        (camera.flags & SceneGuideCamera::InfiniteFar) == 0)
        return false;
    const float sx = static_cast<float>(width) / camera.frameWidth;
    const float sy = static_cast<float>(height) / camera.frameHeight;
    // The camera supplies pixel coordinates. GS XYOFFSET uses sixteenths of a pixel.
    k = {width,
         height,
         static_cast<uint32_t>(mode),
         0,
         (camera.viewportOffset[0] - xy[0] / 16.0f) * sx + jitterX,
         (camera.viewportOffset[1] - xy[1] / 16.0f) * sy + jitterY,
         std::fabs(camera.viewportScale[0] * camera.projectionScale[0] * sx),
         std::fabs(camera.viewportScale[1] * camera.projectionScale[1] * sy),
         16.0f * camera.viewportOffset[2] / zmax,
         16.0f * camera.viewportScale[2] * camera.nearPlane / zmax,
         72.0f * sx,
         72.0f * sy};
    return std::isfinite(k.centreX) && std::isfinite(k.centreY) && std::isfinite(k.focalX) && std::isfinite(k.focalY) &&
           std::isfinite(k.farDepth) && std::isfinite(k.nearSpan) && k.focalX > 0 && k.focalY > 0 && k.nearSpan > 0;
}

// A plane is affine in screen-space reciprocal depth. Fit each axis over four pixels on a continuous surface,
// using only sides whose depths extrapolate to the centre, even if the other side has no depth. Recover the
// view-space normal directly from that plane so small depth errors do not get amplified by subtracting distant
// positions. If neither side fits, omit that axis slope rather than fitting across a silhouette.
// A sample only occludes within the world-space radius the kernel actually covers at this pixel: the screen radius
// is capped (maxRadius), so far surfaces sample a much smaller sphere than the 900-unit reach. Weighting by that
// radius keeps a figure standing hundreds of units in front of a wall from printing its silhouette onto the wall.
// The weight falls off squared over that radius, so a figure's legs a few hundred units away do not stamp streaks
// onto the ground around it (issue #55; Rynn is about 900 units tall, as tall as the reach). A pixel whose slope cannot
// be fitted on an axis gets no occlusion: a level plane facing the camera would make every nearer sample count as an
// occluder, which drew dark lines along triangle edges and thin geometry. The angle bias ignores the shallow creases
// between large terrain and water triangles, which otherwise outlined every polygon of a river bed (issue #54).
// With distance the reach shrinks on screen, until the shading of a real fold in the terrain is a band a few pixels
// wide that reads as a line drawn along the polygon edge (issue #55, seen from the air). Occlusion fades out between
// half and a fifth of the capped screen radius, about 5,700 to 14,300 units away at the game's usual field of view.
//
// Two passes (issues #46 and #55, third round). With the same few sample offsets at every pixel each silhouette edge is
// stamped onto the surface behind it once per sample: parallel stripes that hang in the air beside figures, shelves and
// posts. So `main` turns the 8 directions and shifts the distances by a 4 x 4 pixel pattern (16 turns, each with its
// own distances: 128 directions), and `resolve` averages exactly one pattern (4 x 4 pixels) over the pixels that lie on
// the same surface, which leaves a smooth shade. Target of `main`: x = occlusion / maxOcclusion, y = 1 where it is
// known (a pixel without a fitted slope takes the average of its neighbours on the same surface).
inline constexpr char hlsl[] = R"HLSL(
cbuffer Ao : register(b0) { uint4 dims; float4 camera; float4 zmap; };
Texture2D<float> Depth : register(t0);
Texture2D<float2> Occlusion : register(t1);
static const float reach = 900.0;
static const float angleBias = 0.2;
static const float maxOcclusion = 0.45;
float depthAt(int2 p) {
    if (any(p < 0) || any(p >= int2(dims.xy))) return 0;
    return Depth.Load(int3(p, 0)) - zmap.x;
}
float depthSlope(int2 p, int2 axis, float depth, out bool fitted) {
    float l1 = depthAt(p - axis), l2 = depthAt(p - 2 * axis);
    float r1 = depthAt(p + axis), r2 = depthAt(p + 2 * axis);
    float errL = abs((l1 - l2) - (depth - l1));
    float errR = abs((r1 - depth) - (r2 - r1));
    float tolerance = 4.8e-7 * max(abs(zmap.x), depth);
    bool left = min(l1, l2) > 0 && errL <= tolerance;
    bool right = min(r1, r2) > 0 && errR <= tolerance;
    fitted = left || right;
    if (left && right) return (r2 - l2) * 0.25;
    if (left) return (depth - l2) * 0.5;
    return right ? (r2 - depth) * 0.5 : 0;
}
float3 positionAt(int2 p, float z) {
    return float3((float2(p) + 0.5 - camera.xy) * (z / camera.zw), z);
}
float2 main(float4 pixel : SV_Position) : SV_Target {
    int2 p = int2(pixel.xy);
    float depth = depthAt(p);
    if (depth <= 0) return 0;
    float3 center = positionAt(p, zmap.y / depth);
    float2 radius = min(zmap.zw, reach * camera.zw / center.z);
    if (min(radius.x, radius.y) < 2.0) return float2(0, 1);
    bool fittedX, fittedY;
    float2 slope = float2(depthSlope(p, int2(1,0), depth, fittedX), depthSlope(p, int2(0,1), depth, fittedY));
    if (!fittedX || !fittedY) return 0;
    float3 plane = float3(slope * camera.zw, depth - dot(pixel.xy - camera.xy, slope));
    float inverseNormalLength = rsqrt(dot(plane, plane));
    float falloff = max(radius.x / camera.z, radius.y / camera.w) * center.z;
    int steps = dims.z == 2 ? 4 : 2;
    // Both parts of the pattern take all 16 values once in every 4 x 4 pixels; 5 * turn spreads the pairs evenly.
    int turn = (((p.x + p.y) & 3) << 2) | (p.x & 3);
    float shift = (((turn * 5) & 15) + 0.5) / 16.0;
    float occ = 0;
    [unroll] for (int i = 0; i < 8; ++i) {
        float angle = (i + (turn + 0.5) / 16.0) * 0.7853981634;
        float along = frac(shift + i * 0.6180339887);
        float2 dir = float2(cos(angle), sin(angle));
        float horizon = 0;
        for (int j = 0; j < steps; ++j) {
            float fraction = (j + along) / steps;
            int2 q = p + int2(round(dir * radius * (fraction * fraction)));
            float sampleDepth = depthAt(q);
            if (sampleDepth <= 0) continue;
            float sampleZ = zmap.y / sampleDepth;
            float3 delta = positionAt(q, sampleZ) - center;
            float dist = length(delta);
            float height = ((sampleDepth - depth) - dot(float2(q - p), slope)) * sampleZ * inverseNormalLength;
            float sine = saturate(((height - 8.0) / max(1.0, dist) - angleBias) / (1.0 - angleBias));
            float weight = saturate(1.0 - dist / falloff);
            weight *= weight;
            float sampleOcclusion = sine * weight;
            if (dims.z == 2) horizon = max(horizon, sampleOcclusion);
            else horizon += sampleOcclusion / steps;
        }
        occ += horizon;
    }
    float distanceFade = smoothstep(0.2, 0.5, min(radius.x / zmap.z, radius.y / zmap.w));
    return float2(distanceFade * min(1.0, occ * (dims.z == 2 ? 0.23 : 0.30) / maxOcclusion), 1);
}
float4 resolve(float4 pixel : SV_Position) : SV_Target {
    int2 p = int2(pixel.xy);
    float depth = depthAt(p);
    if (depth <= 0) return 0;
    float left = depth - depthAt(p - int2(1,0)), right = depthAt(p + int2(1,0)) - depth;
    float up = depth - depthAt(p - int2(0,1)), down = depthAt(p + int2(0,1)) - depth;
    float2 slope = float2(abs(left) < abs(right) ? left : right, abs(up) < abs(down) ? up : down);
    float2 sum = 0;
    [unroll] for (int y = -2; y < 2; ++y)
        [unroll] for (int x = -2; x < 2; ++x) {
            // Relative distance in front of or behind this pixel's plane: a fiftieth of the view distance is another
            // surface.
            float off = abs(depthAt(p + int2(x, y)) - depth - dot(float2(x, y), slope)) / depth;
            float2 value = Occlusion.Load(int3(p + int2(x, y), 0));
            sum += float2(value.x, 1) * (value.y * saturate(1.0 - 50.0 * off));
        }
    return float4(0, 0, 0, sum.y > 0 ? maxOcclusion * sum.x / sum.y : 0);
}
)HLSL";

inline constexpr char wgsl[] = R"WGSL(
struct Ao { dims: vec4u, camera: vec4f, zmap: vec4f }
@group(0) @binding(0) var<uniform> ao: Ao;
@group(0) @binding(8) var Depth: texture_2d<f32>;
@group(0) @binding(9) var Occlusion: texture_2d<f32>;
const reach = 900.0;
const angleBias = 0.2;
const maxOcclusion = 0.45;
@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    let p = array(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}
fn depthAt(p: vec2i) -> f32 {
    if (any(p < vec2i(0)) || any(p >= vec2i(ao.dims.xy))) { return 0.0; }
    return textureLoad(Depth, p, 0).x - ao.zmap.x;
}
// x: the slope, y: 1 when either side fitted
fn depthSlope(p: vec2i, axis: vec2i, depth: f32) -> vec2f {
    let l1 = depthAt(p - axis);
    let l2 = depthAt(p - 2 * axis);
    let r1 = depthAt(p + axis);
    let r2 = depthAt(p + 2 * axis);
    let errL = abs((l1 - l2) - (depth - l1));
    let errR = abs((r1 - depth) - (r2 - r1));
    let tolerance = 4.8e-7 * max(abs(ao.zmap.x), depth);
    let left = min(l1, l2) > 0.0 && errL <= tolerance;
    let right = min(r1, r2) > 0.0 && errR <= tolerance;
    if (left && right) { return vec2f((r2 - l2) * 0.25, 1.0); }
    if (left) { return vec2f((depth - l2) * 0.5, 1.0); }
    return select(vec2f(0.0), vec2f((r2 - depth) * 0.5, 1.0), right);
}
fn positionAt(p: vec2i, z: f32) -> vec3f {
    return vec3f((vec2f(p) + 0.5 - ao.camera.xy) * (z / ao.camera.zw), z);
}
@fragment fn fs(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    let p = vec2i(pixel.xy);
    let depth = depthAt(p);
    if (depth <= 0.0) { return vec4f(0); }
    let center = positionAt(p, ao.zmap.y / depth);
    let radius = min(ao.zmap.zw, reach * ao.camera.zw / center.z);
    if (min(radius.x, radius.y) < 2.0) { return vec4f(0.0, 1.0, 0.0, 0.0); }
    let fitX = depthSlope(p, vec2i(1,0), depth);
    let fitY = depthSlope(p, vec2i(0,1), depth);
    if (min(fitX.y, fitY.y) == 0.0) { return vec4f(0); }
    let slope = vec2f(fitX.x, fitY.x);
    let plane = vec3f(slope * ao.camera.zw, depth - dot(pixel.xy - ao.camera.xy, slope));
    let inverseNormalLength = inverseSqrt(dot(plane, plane));
    let falloff = max(radius.x / ao.camera.z, radius.y / ao.camera.w) * center.z;
    let hbao = ao.dims.z == 2;
    let steps = select(2, 4, hbao);
    let turn = (((p.x + p.y) & 3) << 2u) | (p.x & 3);
    let shift = (f32((turn * 5) & 15) + 0.5) / 16.0;
    var occ = 0.0;
    for (var i = 0; i < 8; i++) {
        let angle = (f32(i) + (f32(turn) + 0.5) / 16.0) * 0.7853981634;
        let along = fract(shift + f32(i) * 0.6180339887);
        let dir = vec2f(cos(angle), sin(angle));
        var horizon = 0.0;
        for (var j = 0; j < steps; j++) {
            let fraction = (f32(j) + along) / f32(steps);
            let q = p + vec2i(round(dir * radius * (fraction * fraction)));
            let sampleDepth = depthAt(q);
            if (sampleDepth <= 0.0) { continue; }
            let sampleZ = ao.zmap.y / sampleDepth;
            let delta = positionAt(q, sampleZ) - center;
            let dist = length(delta);
            let height = ((sampleDepth - depth) - dot(vec2f(q - p), slope)) * sampleZ * inverseNormalLength;
            let sine = saturate(((height - 8.0) / max(1.0, dist) - angleBias) / (1.0 - angleBias));
            var weight = saturate(1.0 - dist / falloff);
            weight *= weight;
            let sampleOcclusion = sine * weight;
            if (hbao) { horizon = max(horizon, sampleOcclusion); }
            else { horizon += sampleOcclusion / f32(steps); }
        }
        occ += horizon;
    }
    let distanceFade = smoothstep(0.2, 0.5, min(radius.x / ao.zmap.z, radius.y / ao.zmap.w));
    return vec4f(distanceFade * min(1.0, occ * select(0.30, 0.23, hbao) / maxOcclusion), 1.0, 0.0, 0.0);
}
@fragment fn resolve(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    let p = vec2i(pixel.xy);
    let depth = depthAt(p);
    if (depth <= 0.0) { return vec4f(0); }
    let left = depth - depthAt(p - vec2i(1,0));
    let right = depthAt(p + vec2i(1,0)) - depth;
    let up = depth - depthAt(p - vec2i(0,1));
    let down = depthAt(p + vec2i(0,1)) - depth;
    let slope = vec2f(select(right, left, abs(left) < abs(right)), select(down, up, abs(up) < abs(down)));
    var sum = vec2f(0.0);
    for (var y = -2; y < 2; y++) {
        for (var x = -2; x < 2; x++) {
            let q = p + vec2i(x, y);
            let off = abs(depthAt(q) - depth - dot(vec2f(f32(x), f32(y)), slope)) / depth;
            if (any(q < vec2i(0)) || any(q >= vec2i(ao.dims.xy))) { continue; }
            let value = textureLoad(Occlusion, q, 0).xy;
            sum += vec2f(value.x, 1.0) * (value.y * saturate(1.0 - 50.0 * off));
        }
    }
    return vec4f(0.0, 0.0, 0.0, select(0.0, maxOcclusion * sum.x / max(sum.y, 1e-6), sum.y > 0.0));
}
)WGSL";

} // namespace gsr::ambient_occlusion
