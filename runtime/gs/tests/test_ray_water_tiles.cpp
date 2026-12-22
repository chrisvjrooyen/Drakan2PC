// WaterTiles (ray_water_tiles.h): a group the map leaves out never holds a pixel whose ray hits a marked triangle.
#include "ray_water_tiles.h"

#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>

using gsr::surface::WaterTiles;

namespace {
struct Vec {
    double x, y, z;
};
double dot(Vec a, Vec b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec sub(Vec a, Vec b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

struct Scene {
    float projection[16]{}, right[3], up[3], forward[3];
    float nearPlane = 16;
    uint32_t width, height;
    float jitter[2];
    double sx, sy;

    Scene(uint32_t w, uint32_t h, double yaw, double pitch, float jx, float jy) : width(w), height(h), jitter{jx, jy} {
        sx = 1.2;
        sy = 1.7;
        projection[0] = float(sx);
        projection[5] = float(sy);
        projection[11] = -1;        // clip w = -view z
        projection[14] = nearPlane; // reverse, infinite
        const Vec f{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
        Vec r = cross(f, {0, 1, 0});
        const double l = std::sqrt(dot(r, r));
        r = {r.x / l, r.y / l, r.z / l};
        const Vec u = cross(r, f);
        const Vec axes[3] = {r, u, f};
        float* const out[3] = {right, up, forward};
        for (int i = 0; i < 3; ++i) {
            out[i][0] = float(axes[i].x);
            out[i][1] = float(axes[i].y);
            out[i][2] = float(axes[i].z);
        }
    }
    WaterTiles::Camera camera() const {
        WaterTiles::Camera c;
        c.projection = projection;
        c.right = right;
        c.up = up;
        c.forward = forward;
        c.nearPlane = nearPlane;
        c.jitter[0] = jitter[0];
        c.jitter[1] = jitter[1];
        return c;
    }
    // The ray of a pixel as ray_water.hlsl builds it, and its first distance.
    Vec ray(uint32_t px, uint32_t py, double& nearest) const {
        const double nx = ((px + .5 - jitter[0]) / width) * 2 - 1, ny = 1 - ((py + .5 - jitter[1]) / height) * 2;
        const double vx = nx / sx, vy = ny / sy;
        Vec d{vx * right[0] + vy * up[0] + forward[0], vx * right[1] + vy * up[1] + forward[1],
              vx * right[2] + vy * up[2] + forward[2]};
        const double l = std::sqrt(dot(d, d));
        d = {d.x / l, d.y / l, d.z / l};
        nearest = std::max(.5, nearPlane / dot(d, {forward[0], forward[1], forward[2]}));
        return d;
    }
};

bool hit(Vec d, double nearest, const float (&t)[3][3]) {
    const Vec a{t[0][0], t[0][1], t[0][2]}, b{t[1][0], t[1][1], t[1][2]}, c{t[2][0], t[2][1], t[2][2]};
    const Vec e1 = sub(b, a), e2 = sub(c, a), p = cross(d, e2);
    const double det = dot(e1, p);
    if (det == 0)
        return false;
    const Vec s{-a.x, -a.y, -a.z};
    const double u = dot(s, p) / det;
    const Vec q = cross(s, e1);
    const double v = dot(d, q) / det, at = dot(e2, q) / det;
    return u >= 0 && v >= 0 && u + v <= 1 && at >= nearest;
}
} // namespace

int main() {
    // The size the shader's array holds, and one row of groups too many.
    {
        const Scene s(4096, 4096, 0, 0, 0, 0);
        WaterTiles tiles;
        assert(tiles.reset(4096, 4096, s.camera()) && tiles.columns() == 512 && tiles.marked() == 0);
        assert(!tiles.reset(4096, 4104, s.camera()) && !tiles.usable());
        assert(!tiles.reset(0, 16, s.camera()));
    }
    std::mt19937 random(7);
    std::uniform_real_distribution<double> unit(-1, 1);
    uint64_t hits = 0, groups = 0, marked = 0;
    for (int scene = 0; scene < 240; ++scene) {
        const uint32_t w = 90 + random() % 60, h = 80 + random() % 60; // rarely a multiple of the group size
        const Scene s(w, h, 3 * unit(random), 1.2 * unit(random), float(.5 * unit(random)), float(.5 * unit(random)));
        WaterTiles tiles;
        assert(tiles.reset(w, h, s.camera()));
        float t[3][3];
        const double reach = scene % 3 == 0 ? 60 : scene % 3 == 1 ? 900 : 20000; // around the near plane .. far away
        const double size = scene % 2 ? .2 : 1.5;
        const Vec centre{reach * unit(random), reach * unit(random), reach * unit(random)};
        for (auto& p : t) {
            p[0] = float(centre.x + size * reach * unit(random));
            p[1] = float(centre.y + size * reach * unit(random));
            p[2] = float(centre.z + size * reach * unit(random));
        }
        tiles.mark(t[0], t[1], t[2]);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                double nearest;
                const Vec d = s.ray(x, y, nearest);
                if (hit(d, nearest, t)) {
                    ++hits;
                    assert(tiles.test(x / 8, y / 8));
                }
            }
        groups += uint64_t(tiles.columns()) * tiles.rows();
        marked += tiles.marked();
    }
    std::printf("%llu hits inside the map, %llu of %llu groups marked\n", (unsigned long long)hits,
                (unsigned long long)marked, (unsigned long long)groups);
    assert(hits > 100000 && marked < groups);
    // A small triangle in front of the camera marks its own groups only; one behind it none; a broken one all.
    {
        const Scene s(800, 800, 0, 0, 0, 0);
        WaterTiles tiles;
        const float in[3][3] = {{0, 0, 1000}, {20, 0, 1000}, {0, 20, 1000}};
        const float behind[3][3] = {{0, 0, -1000}, {20, 0, -1000}, {0, 20, -1000}};
        tiles.reset(800, 800, s.camera());
        tiles.mark(behind[0], behind[1], behind[2]);
        assert(tiles.marked() == 0);
        tiles.mark(in[0], in[1], in[2]);
        assert(tiles.marked() > 0 && tiles.marked() <= 12);
        const float broken[3] = {NAN, 0, 0};
        tiles.mark(in[0], broken, in[2]);
        assert(tiles.marked() == 100 * 100 && tiles.test(99, 99));
    }
    std::puts("water tiles passed");
    return 0;
}
