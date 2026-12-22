// Which 8x8 pixel groups of the ray composition can show water (backend neutral, unit tested).
//
// The composition (ray_water.hlsl, main) looks for water with one ray per pixel and a pixel is water only where that
// ray also meets a triangle of this frame's water coverage: the water the game itself drew. Those triangles are known
// on the CPU, so their projection says beforehand which groups cannot contain a water pixel. Such a group is composed
// by the shader without any water code (RAY_DRY_COMPOSE), which writes the same colour there without tracing.
//
// The map is conservative: a triangle is clipped at the near plane, widened by kMargin pixels, and marks every group
// its outline or inside touches. Anything that cannot be bounded marks everything.
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gsr::surface {

class WaterTiles {
public:
    static constexpr uint32_t kGroup = 8;             // pixels per thread group side (numthreads of main)
    static constexpr uint32_t kMaxBits = 512u * 512u; // a 4096x4096 picture; the shader's array holds as many
    static constexpr double kMargin = 1.5;            // pixels

    // The camera of the pass, as its constants hold it: row vectors, view = (right, up, -forward) of a camera-relative
    // position, and the raster jitter in pixels.
    struct Camera {
        const float* projection = nullptr; // 16 floats, row major
        const float* right = nullptr;      // 3 floats each
        const float* up = nullptr;
        const float* forward = nullptr;
        float nearPlane = 0;
        float jitter[2]{};
    };

    // Starts an empty map. False: the picture has more groups than the shader's array; the map is not usable.
    bool reset(uint32_t width, uint32_t height, const Camera& camera) {
        m_width = width;
        m_height = height;
        m_columns = (width + kGroup - 1) / kGroup;
        m_rows = (height + kGroup - 1) / kGroup;
        m_camera = camera;
        m_everything = false;
        m_usable = width && height && uint64_t(m_columns) * m_rows <= kMaxBits && camera.nearPlane > 0;
        m_words.assign(m_usable ? (size_t(m_columns) * m_rows + 31) / 32 : 0, 0u);
        return m_usable;
    }

    // One triangle: three camera-relative positions, x y z each.
    void mark(const float* a, const float* b, const float* c) {
        if (!m_usable || m_everything)
            return;
        const float* const in[3] = {a, b, c};
        View view[3];
        for (unsigned i = 0; i < 3; ++i) {
            const double x = in[i][0], y = in[i][1], z = in[i][2];
            const auto dot = [&](const float* v) { return x * v[0] + y * v[1] + z * v[2]; };
            view[i] = {dot(m_camera.right), dot(m_camera.up), dot(m_camera.forward)};
            if (!std::isfinite(view[i].x) || !std::isfinite(view[i].y) || !std::isfinite(view[i].depth))
                return markAll();
        }
        // The rays start at the near plane (or later): what lies in front of it cannot be hit.
        const double nearest = double(m_camera.nearPlane) * .99;
        Pixel pixels[4];
        unsigned count = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const View &p = view[i], &q = view[(i + 1) % 3];
            const bool pIn = p.depth >= nearest, qIn = q.depth >= nearest;
            if (pIn && !project(p, pixels[count++]))
                return markAll();
            if (pIn != qIn) {
                const double t = (nearest - p.depth) / (q.depth - p.depth);
                if (!project({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, nearest}, pixels[count++]))
                    return markAll();
            }
        }
        if (count >= 3)
            fill(pixels, count);
    }

    void markAll() {
        m_everything = true;
        std::fill(m_words.begin(), m_words.end(), ~0u);
    }

    bool usable() const { return m_usable; }
    uint32_t columns() const { return m_columns; }
    uint32_t rows() const { return m_rows; }
    bool test(uint32_t column, uint32_t row) const {
        const uint32_t bit = row * m_columns + column;
        return (m_words[bit / 32] >> (bit % 32)) & 1u;
    }
    // Groups marked, of columns() * rows().
    uint32_t marked() const {
        if (m_everything)
            return m_columns * m_rows;
        uint32_t n = 0;
        for (const uint32_t word : m_words)
            n += uint32_t(std::popcount(word));
        return n;
    }
    // Bit row * columns() + column, 32 to a word: the layout the shader reads.
    const std::vector<uint32_t>& words() const { return m_words; }

private:
    struct View {
        double x, y, depth;
    };
    struct Pixel {
        double x, y;
    };

    // The pixel index whose ray passes through the point: main() aims at (index + .5 - jitter) / size.
    bool project(const View& v, Pixel& out) const {
        const float* m = m_camera.projection;
        const double x = v.x, y = v.y, z = -v.depth;
        const double cx = x * m[0] + y * m[4] + z * m[8] + m[12];
        const double cy = x * m[1] + y * m[5] + z * m[9] + m[13];
        const double cw = x * m[3] + y * m[7] + z * m[11] + m[15];
        if (!(cw > 0))
            return false;
        out.x = (cx / cw * .5 + .5) * m_width - .5 + m_camera.jitter[0];
        out.y = (.5 - cy / cw * .5) * m_height - .5 + m_camera.jitter[1];
        return std::isfinite(out.x) && std::isfinite(out.y);
    }

    void fill(const Pixel* p, unsigned count) {
        double top = p[0].y, bottom = p[0].y, west = p[0].x, east = p[0].x;
        for (unsigned i = 1; i < count; ++i) {
            top = std::min(top, p[i].y);
            bottom = std::max(bottom, p[i].y);
            west = std::min(west, p[i].x);
            east = std::max(east, p[i].x);
        }
        top -= kMargin;
        bottom += kMargin;
        west -= kMargin;
        east += kMargin;
        if (bottom < 0 || top > double(m_height - 1) || east < 0 || west > double(m_width - 1))
            return;
        const auto first = uint32_t(std::max(top, 0.0)) / kGroup;
        const auto last = std::min(uint32_t(std::min(bottom, double(m_height - 1))) / kGroup, m_rows - 1);
        const auto column = [&](double x) { return uint32_t(std::clamp(x, 0.0, double(m_width - 1))) / kGroup; };
        const uint32_t boxFrom = column(west), boxTo = column(east);
        // Most water triangles are small: their box is hardly larger than their outline, and following the outline
        // costs more than composing a group too many.
        if (last - first <= 1 && boxTo - boxFrom <= 1) {
            for (uint32_t row = first; row <= last; ++row)
                markSpan(row, boxFrom, boxTo);
            return;
        }
        for (uint32_t row = first; row <= last; ++row) {
            // The outline's extent within the group row's pixels (widened): a convex shape covers no more than that.
            const double y0 = double(row) * kGroup - kMargin, y1 = double(row) * kGroup + (kGroup - 1) + kMargin;
            double left = 1e300, right = -1e300;
            for (unsigned i = 0; i < count; ++i) {
                const Pixel &a = p[i], &b = p[(i + 1) % count];
                const double low = std::min(a.y, b.y), high = std::max(a.y, b.y);
                if (high < y0 || low > y1)
                    continue;
                const auto at = [&](double y) { return a.x + (b.x - a.x) * ((y - a.y) / (b.y - a.y)); };
                const double xa = a.y == b.y ? a.x : at(std::clamp(a.y, y0, y1));
                const double xb = a.y == b.y ? b.x : at(std::clamp(b.y, y0, y1));
                left = std::min({left, xa, xb});
                right = std::max({right, xa, xb});
            }
            if (left > right)
                continue;
            left -= kMargin;
            right += kMargin;
            if (right < 0 || left > double(m_width - 1))
                continue;
            markSpan(row, column(left), column(right));
        }
    }

    // Groups from..to (inclusive) of one row, a word at a time.
    void markSpan(uint32_t row, uint32_t from, uint32_t to) {
        const uint32_t first = row * m_columns + from, last = row * m_columns + to;
        const uint32_t head = ~0u << (first % 32), tail = ~0u >> (31 - last % 32);
        if (first / 32 == last / 32) {
            m_words[first / 32] |= head & tail;
            return;
        }
        m_words[first / 32] |= head;
        for (uint32_t word = first / 32 + 1; word < last / 32; ++word)
            m_words[word] = ~0u;
        m_words[last / 32] |= tail;
    }

    Camera m_camera;
    uint32_t m_width = 0, m_height = 0, m_columns = 0, m_rows = 0;
    bool m_usable = false, m_everything = false;
    std::vector<uint32_t> m_words;
};

} // namespace gsr::surface
