#include "ray_water.h"
#include "ray_world_cache.h"
#include "surface_gpu.h"
#include <d3d11.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <wrl/client.h>
#include <cassert>
#include <array>
#include <iostream>
#include <cstring>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <fstream>
#include <cstdio>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
int main(int argc, char** argv) {
    {
        gsr::SceneModelMesh a;
        a.identity = 42;
        a.topology = 7;
        a.triangles.resize(1);
        auto b = a;
        assert(gsr::surface::sameModelGeometry(a, b));
        b.triangles[0].position[0][0] = 1;
        assert(!gsr::surface::sameModelGeometry(a, b)); // even a colliding identity must not reuse a pose
        b = a;
        b.triangles[0].uv[1][0] = .5f;
        assert(!gsr::surface::sameModelGeometry(a, b));
        b = a;
        b.triangles[0].material = 3;
        assert(!gsr::surface::sameModelGeometry(a, b));
        b = a;
        ++b.topology;
        assert(!gsr::surface::sameModelGeometry(a, b));
        b = a;
        b.triangles.clear();
        assert(!gsr::surface::sameModelGeometry(a, b));
    }
    assert(gsr::surface::rayDiagnosticEffects("") == 0 && gsr::surface::rayDiagnosticEffects("invalid") == 0);
    assert(gsr::surface::rayDiagnosticEffects("ao") == 64 && gsr::surface::rayDiagnosticEffects("direct") == 32 &&
           gsr::surface::rayDiagnosticEffects("receiver") == 128);
    // Runtime flags are read once, on first use: set the lost-signal hooks before anything reads them.
    const bool lostSignal = argc > 1 && std::strcmp(argv[1], "--lost-signal") == 0;
    // GSR_WATER_COVERAGE_DEBUG=7 writes the vertical foam band (red) and the shoreline band left after the bed slope
    // limit (green) of each water pixel.
    const bool foamBand = argc > 1 && std::strcmp(argv[1], "--foam-band") == 0;
    if (foamBand)
        _putenv_s("GSR_WATER_COVERAGE_DEBUG", "7");
    // --cache-check compares every byte the ray pass packs and uploads with a fresh serial pack.
    if (argc > 1 && std::strcmp(argv[1], "--cache-check") == 0)
        _putenv_s("GSR_RAY_CPU_CACHE_CHECK", "1");
    if (lostSignal) {
        _putenv_s("GSR_RAY_TEST_DROP_SIGNAL", "2");
        _putenv_s("GSR_RAY_WATCHDOG_MS", "300");
    }
    // Compare warm blocks with cold packing across boundary and invalidation changes.
    {
        using namespace gsr::surface;
        RayWorldCache warm;
        std::vector<Triangle> input(513);
        for (size_t i = 0; i < input.size(); ++i) {
            auto& t = input[i];
            t.p[0] = {float(i), 0, 0};
            t.p[1] = {float(i), 2, 0};
            t.p[2] = {float(i), 0, 3};
            t.water = i % 3 != 0;
            t.shadowGeometry = i % 3 != 1;
            t.texture = uint32_t(i % 4);
        }
        for (unsigned step = 0; step < 12; ++step) {
            if (step == 2)
                input[255].opacity[1] = .25f;
            if (step == 3)
                input[256].uv[2][1] = .75f;
            if (step == 4)
                std::swap(input[0], input[512]);
            if (step == 5)
                input.resize(255);
            if (step == 6)
                input.resize(514, input[0]);
            if (step == 7) {
                input[300].vertexLit = true;
                input[300].lighting[1][2] = .8f;
            }
            if (step == 8) {
                input[301].alphaTest = 4;
                input[301].alphaReference = 64;
            }
            if (step == 9)
                input.clear();
            if (step == 10)
                input.resize(257);
            RayWorldCache cold;
            std::vector<Point> a, b;
            std::vector<std::array<float, 4>> x, y;
            uint32_t ac[3]{}, bc[3]{};
            Point origin{float(step), float(step * 2), -float(step)};
            const size_t textures = step < 8 ? 4 : 2;
            assert(warm.append(input, origin, textures, a, x, ac) == cold.append(input, origin, textures, b, y, bc));
            assert(std::memcmp(ac, bc, sizeof(ac)) == 0 && a.size() == b.size() && x == y);
            if (step == 1)
                assert(warm.rebuiltBlocks() == 0);
            if (step == 2 || step == 3)
                assert(warm.rebuiltBlocks() == 1);
            if (!a.empty())
                assert(std::memcmp(a.data(), b.data(), a.size() * sizeof(Point)) == 0);
        }
        std::cout << "World cache block boundaries, camera motion, mutations, shrink/grow and empty scenes passed\n";
    }
    // Welded vertex normals: a 30 degree ridge smooths at its shared corners, a cube corner (90 degree faces) stays
    // sharp, and the packed normal is an exact integer float.
    {
        using namespace gsr::surface;
        const float s = std::sin(15 * 3.14159265f / 180), k = std::cos(15 * 3.14159265f / 180);
        const Point ridge[2][3] = {{{-k, 0, -s}, {0, 0, 0}, {0, 1, 0}}, {{0, 0, 0}, {k, 0, -s}, {0, 1, 0}}};
        std::vector<Point> normals;
        smoothNormals(2, [&](size_t i, Point(&p)[3]) { std::copy(ridge[i], ridge[i] + 3, p); }, normals);
        assert(std::abs(normals[1].x) < 1e-6f && std::abs(normals[1].z - 1) < 1e-6f);     // shared corner
        assert(std::abs(normals[0].x + s) < 1e-6f && std::abs(normals[0].z - k) < 1e-6f); // unshared corner
        const Point cube[3][3] = {
            {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {{0, 0, 0}, {0, 0, 1}, {1, 0, 0}}};
        smoothNormals(3, [&](size_t i, Point(&p)[3]) { std::copy(cube[i], cube[i] + 3, p); }, normals);
        for (unsigned i = 0; i < 3; ++i) {
            const auto face = faceNormal(cube[i]);
            assert(std::abs(normals[i * 3].x - face.x) + std::abs(normals[i * 3].y - face.y) +
                       std::abs(normals[i * 3].z - face.z) <
                   1e-6f);
        }
        for (const Point n : {Point{0, 0, 1}, Point{0, 0, -1}, Point{.6f, -.8f, 0}, Point{-.3f, .2f, -.93f}}) {
            const float packed = packNormal(n);
            assert(packed >= 0 && packed < 16777216 && packed == std::floor(packed));
        }
        std::cout << "Welded normals smooth shallow ridges, keep hard corners and pack exactly\n";
    }
    const bool benchmarkTransport = argc > 1 && std::strcmp(argv[1], "--benchmark-transport") == 0;
    const bool benchmark = benchmarkTransport || (argc > 1 && std::strcmp(argv[1], "--benchmark") == 0);
    ComPtr<ID3D12Debug> debug;
    if (!benchmark && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
        debug->EnableDebugLayer();
        std::cout << "D3D12 debug layer enabled\n";
    } else
        std::cout << "D3D12 debug layer unavailable; hardware assertions still active\n";
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device,
                                   nullptr, &context);
    assert(SUCCEEDED(hr));
    gsr::surface::RayWater water(device.Get(), context.Get());
    std::cout << water.status() << '\n';
    if (!water.ready())
        return 77;
    const unsigned w = benchmark ? 1024 : 64, h = w;
    auto texture = [&](DXGI_FORMAT format) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> t;
        assert(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &t)));
        return t;
    };
    auto color = texture(DXGI_FORMAT_R16G16B16A16_FLOAT), output = texture(DXGI_FORMAT_R16G16B16A16_FLOAT),
         depth = texture(DXGI_FORMAT_R32_FLOAT);
    auto clear = [&](ID3D11Texture2D* t, const std::array<float, 4>& c) {
        ComPtr<ID3D11RenderTargetView> r;
        assert(SUCCEEDED(device->CreateRenderTargetView(t, nullptr, &r)));
        context->ClearRenderTargetView(r.Get(), c.data());
    };
    clear(color.Get(), {.2f, .2f, .2f, .5f});
    clear(output.Get(), {.9f, .1f, .2f, .5f});
    clear(depth.Get(), {.001f, 0, 0, 0});
    gsr::nr::guides::FrameConstants c;
    c.currentViewToClip[0] = c.currentViewToClip[5] = 1;
    c.currentViewToClip[11] = -1;
    c.currentViewToClip[14] = 32;
    c.clipToCameraView[0] = c.clipToCameraView[5] = 1;
    c.clipToCameraView[11] = 1.f / 32;
    c.clipToCameraView[14] = -1;
    c.cameraRight[0] = 1;
    c.cameraUp[1] = 1;
    c.cameraForward[2] = -1;
    c.nearPlane = 32;
    std::vector<gsr::surface::Triangle> triangles;
    using P = gsr::surface::Point;
    auto quad = [&](P a, P b, P d, P e, std::array<float, 3> color, bool water) {
        gsr::surface::Triangle t{{a, b, d}, {color[0], color[1], color[2]}, water};
        triangles.push_back(t);
        t.p[0] = a;
        t.p[1] = d;
        t.p[2] = e;
        triangles.push_back(t);
    };
    quad({-1000, -100, -1}, {1000, -100, -1}, {1000, -100, -1000}, {-1000, -100, -1000}, {.5f, .5f, .5f}, false);
    quad({-400, -100, -200}, {400, -100, -200}, {400, 500, -200}, {-400, 500, -200}, {2, .2f, .2f}, false);
    quad({-300, -20, -30}, {300, -20, -30}, {300, -20, -300}, {-300, -20, -300}, {.2f, .3f, .4f}, true);
    std::ofstream snapshots;
    if (const char* path = std::getenv("GSR_RAY_TEST_SNAPSHOTS")) {
        snapshots.open(path, std::ios::binary | std::ios::trunc);
        assert(snapshots.is_open());
    }
    auto read = [&](ID3D11Texture2D* source = nullptr) {
        auto* result = source ? source : output.Get();
        D3D11_TEXTURE2D_DESC d{};
        result->GetDesc(&d);
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> t;
        assert(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &t)));
        context->CopyResource(t.Get(), result);
        D3D11_MAPPED_SUBRESOURCE m{};
        assert(SUCCEEDED(context->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m)));
        std::vector<uint16_t> data(w * h * 4);
        for (unsigned y = 0; y < h; ++y)
            std::memcpy(data.data() + y * w * 4, static_cast<const char*>(m.pData) + y * m.RowPitch, w * 8);
        context->Unmap(t.Get(), 0);
        if (!source && snapshots.is_open()) {
            snapshots.write(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(data[0]));
            assert(snapshots.good());
        }
        return data;
    };
    if (benchmark) {
        // Fixed geometry, camera, time and input textures isolate renderer cost.
        // No validation readback or debug layer is inside the timed interval.
        // Match the existing z=-200 wall and y=-100 floor rather than placing raster receivers kilometres
        // beyond the ray scene. Both benchmark modes use this identical scene; GI/specular now perform actual
        // secondary transport across the upper opaque wall instead of returning after failed primary searches.
        std::vector<float> depths(w * h);
        for (unsigned y = 0; y < h; ++y) {
            const float ndcY = 1 - 2 * (y + .5f) / h;
            const float receiverDepth = ndcY >= -.5f ? 32.f / 200 : 32.f * -ndcY / 100;
            for (unsigned x = 0; x < w; ++x)
                depths[y * w + x] = receiverDepth;
        }
        // The offscreen wall supplies genuine textured/native-colour radiance to the diffuse/reflected rays.
        quad({-2000, -2000, 400}, {2000, -2000, 400}, {2000, 2000, 400}, {-2000, 2000, 400}, {.4f, .3f, .2f}, false);
        context->UpdateSubresource(depth.Get(), 0, nullptr, depths.data(), w * 4, 0);
        gsr::SceneModels lighting;
        lighting.level = 1;
        lighting.lighting.ambient[0] = lighting.lighting.ambient[1] = lighting.lighting.ambient[2] = .25f;
        gsr::SceneLight sun;
        sun.vector[1] = .8f;
        sun.vector[2] = .6f;
        sun.color[0] = sun.color[1] = sun.color[2] = 1;
        lighting.lighting.lights.push_back(sun);
        gsr::surface::RayOptions effects{true, true};
        effects.globalIllumination = effects.materialReflections = benchmarkTransport;
        std::cout << "Benchmark transport=" << benchmarkTransport << '\n';
        std::vector<double> samples, gpu;
        // GPU time: the D3D11 timeline waits for the D3D12 ray pass, so timestamps around
        // one frame bracket its input copies, the pass itself and the output copy.
        D3D11_QUERY_DESC disjointDesc{D3D11_QUERY_TIMESTAMP_DISJOINT}, stampDesc{D3D11_QUERY_TIMESTAMP};
        ComPtr<ID3D11Query> disjoint, begin, finish;
        assert(SUCCEEDED(device->CreateQuery(&disjointDesc, &disjoint)) &&
               SUCCEEDED(device->CreateQuery(&stampDesc, &begin)) &&
               SUCCEEDED(device->CreateQuery(&stampDesc, &finish)));
        for (unsigned frame = 0; frame < 120; ++frame) {
            context->Begin(disjoint.Get());
            context->End(begin.Get());
            auto start = std::chrono::steady_clock::now();
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &lighting, effects));
            auto end = std::chrono::steady_clock::now();
            context->End(finish.Get());
            context->End(disjoint.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
            UINT64 t0 = 0, t1 = 0;
            while (context->GetData(disjoint.Get(), &frequency, sizeof(frequency), 0) == S_FALSE) {
            }
            while (context->GetData(begin.Get(), &t0, sizeof(t0), 0) == S_FALSE) {
            }
            while (context->GetData(finish.Get(), &t1, sizeof(t1), 0) == S_FALSE) {
            }
            if (frame >= 20) {
                samples.push_back(std::chrono::duration<double, std::milli>(end - start).count());
                if (!frequency.Disjoint)
                    gpu.push_back(double(t1 - t0) * 1000. / double(frequency.Frequency));
            }
        }
        std::sort(samples.begin(), samples.end());
        std::sort(gpu.begin(), gpu.end());
        if (!gpu.empty())
            std::cout << "BENCHMARK gpu_median_ms=" << gpu[gpu.size() / 2] << " gpu_samples=" << gpu.size() << "\n";
        auto result = read();
        for (unsigned i = 0; i < w * h; ++i)
            for (unsigned j = 0; j < 3; ++j)
                assert((result[i * 4 + j] & 0x7c00) != 0x7c00);
        if (benchmarkTransport) {
            // Validate outside the timed interval that this benchmark did not silently become a no-hit pass.
            auto baselineEffects = effects;
            baselineEffects.globalIllumination = baselineEffects.materialReflections = false;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &lighting,
                                baselineEffects));
            const auto baseline = read();
            unsigned changed = 0;
            for (unsigned i = 0; i < w * h / 2; ++i)
                changed += result[i * 4] != baseline[i * 4];
            assert(changed > w * h / 8);
            std::cout << "BENCHMARK opaque_transport_changed_pixels=" << changed << '\n';
        }
        std::cout << "BENCHMARK median_ms=" << (samples[49] + samples[50]) * .5 << " p95_ms=" << samples[94]
                  << " samples=" << samples.size() << "\n";
        return 0;
    }
    // Depth of the bed under each pixel row: view distance along -z of `distance(ndcY)` (near 32, reverse Z).
    auto bedDepth = [&](auto distance) {
        std::vector<float> depths(w * h, 0.f);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const float ndcY = 1 - 2 * (y + .5f) / h, s = distance(ndcY, x);
                depths[y * w + x] = s > 0 ? 32.f / s : 0.f;
            }
        context->UpdateSubresource(depth.Get(), 0, nullptr, depths.data(), w * 4, 0);
    };
    auto halfToFloat = [](uint16_t v) {
        const int e = (v >> 10) & 31, m = v & 1023;
        const float f = e ? std::ldexp(1.f + m / 1024.f, e - 15) : std::ldexp(m / 1024.f, -14);
        return v & 0x8000 ? -f : f;
    };
    if (foamBand) {
        // Water at y = -20. Left columns: a bed rising away from the camera that meets the surface at z = -100 (slope
        // .3). Right columns: a flat bank 5 units under the surface, which the vertical band alone covers with foam.
        bedDepth([&](float ndcY, unsigned x) {
            return x < w / 2 ? 50.f / (.3f - ndcY) : ndcY < 0 ? -25.f / ndcY : 0.f;
        });
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false));
        const auto band = read();
        const auto at = [&](unsigned x, unsigned y) { return size_t(y * w + x) * 4; };
        const size_t sloped = at(16, 40), flat = at(48, 40);
        std::cout << "foam band sloped " << halfToFloat(band[sloped]) << ' ' << halfToFloat(band[sloped + 1])
                  << ", flat " << halfToFloat(band[flat]) << ' ' << halfToFloat(band[flat + 1]) << '\n';
        assert(halfToFloat(band[sloped]) > .8f && halfToFloat(band[sloped + 1]) > .8f); // a shore keeps its foam
        assert(halfToFloat(band[flat]) > .8f &&
               halfToFloat(band[flat + 1]) < .01f); // a flat bank under the surface does not
        std::cout << "Shoreline foam stays on sloped shores and leaves flat shallow banks\n";
        // Issue #54: the native surface (y = -20) meets the sloped bed at z = -100, screen height -.2. On the left the
        // raster layers go on up the bank, on the right they end at that line. Foam belongs to the drawn edge only.
        bedDepth([](float ndcY, unsigned) { return 50.f / (.3f - ndcY); });
        std::vector<gsr::surface::Triangle> layers;
        auto screen = [&](float x0, float x1, float top) {
            gsr::surface::Triangle t;
            t.water = true;
            t.shadowGeometry = false;
            t.p[0] = {x0, -40, -40};
            t.p[1] = {x1, -40, -40};
            t.p[2] = {x1, top * 40, -40};
            layers.push_back(t);
            t.p[1] = {x1, top * 40, -40};
            t.p[2] = {x0, top * 40, -40};
            layers.push_back(t);
        };
        screen(-40, 0, 1);
        screen(0, 40, -.2f);
        gsr::surface::RayOptions covered;
        covered.requireWaterCoverage = true;
        water.setStaticWorld(triangles, 1, 1);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, layers, 1, false, {}, nullptr, covered));
        const auto drawn = read();
        water.setStaticWorld({}, 0, 0);
        const size_t open = at(16, 40), bank = at(16, 37), edge = at(48, 40), dryBank = at(48, 36);
        std::cout << "drawn edge: open " << halfToFloat(drawn[open + 1]) << ", bank " << halfToFloat(drawn[bank]) << ' '
                  << halfToFloat(drawn[bank + 1]) << ", edge " << halfToFloat(drawn[edge + 1]) << std::endl;
        assert(halfToFloat(drawn[open]) > .8f && halfToFloat(drawn[open + 1]) < .01f); // no stripe in open water
        assert(halfToFloat(drawn[bank]) > .8f && halfToFloat(drawn[bank + 1]) < .01f); // the bank strip is water too
        assert(halfToFloat(drawn[edge + 1]) > .8f);                                    // the visible shore keeps foam
        const auto before = read(color.Get());
        assert(drawn[dryBank] == before[dryBank]); // nothing drawn there: the bank stays as it was
        std::cout << "Shoreline foam follows the edge of the drawn water\n";
        return 0;
    }
    if (lostSignal) {
        // Pass 2 never signals D3D11 (a lost cross-API signal). The readback after it waits for that value on the
        // GPU and would block forever; the watchdog must release the shared fences and turn the pass off.
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        read();
        const auto start = std::chrono::steady_clock::now();
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        read();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::cout << "Lost consumer signal released after " << ms << " ms: " << water.status() << '\n';
        assert(ms < 10000 && !water.ready() && water.status().find("watchdog") != std::string::npos);
        // Later frames bypass the pass and still complete.
        assert(!water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        read();
        std::cout << "Watchdog recovered from a lost consumer signal\n";
        return 0;
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false));
    auto off = read();
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    auto on = read();
    {
        auto inPlace = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
        context->CopyResource(inPlace.Get(), color.Get());
        auto frame = triangles;
        assert(water.submit(inPlace.Get(), depth.Get(), inPlace.Get(), c, frame, 1, true, {}, nullptr));
        assert(read(inPlace.Get()) == on);
        water.finish();
    }
    {
        // GSR_VERTEX_SURFACE=gpu: the dry frame triangles handed over as GPU-built slots (the shared texture written
        // here with the CPU packing, with inactive NaN slots between them) give the picture of the same triangles in
        // the frame list. Frame triangles of draws are no shadow geometry, in both runs.
        using namespace gsr::surface;
        std::vector<Triangle> list = triangles, keep, moved;
        for (auto& t : list)
            if (!t.water)
                t.shadowGeometry = false;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, list, 1, true));
        const auto reference = read();
        for (const auto& t : list)
            (t.water ? keep : moved).push_back(t);
        assert(!moved.empty() && !keep.empty());
        GpuFrameTriangles gpu;
        gpu.slots = uint32_t(moved.size() * 2 + 1);
        unsigned writes = 0;
        gpu.write = [&](ID3D11UnorderedAccessView*, ID3D11Texture2D* texture, Point origin, uint32_t textures) {
            const GpuSurfaceLayout layout{gpu.slots};
            std::vector<uint32_t> words(size_t(layout.rows()) * GpuSurfaceLayout::kRowWords, 0);
            for (uint32_t slot = 0; slot < gpu.slots; ++slot) {
                float positions[9];
                Attribute attributes[kTriangleAttributes]{};
                if (slot % 2) {
                    packFrameTriangle(moved[slot / 2], origin, textures, positions, attributes);
                } else
                    std::fill(positions, positions + 9, std::nanf(""));
                std::memcpy(words.data() + size_t(slot) * 9, positions, sizeof(positions));
                std::memcpy(words.data() + layout.attributeOffset() / 4 + size_t(slot) * kTriangleAttributes * 4,
                            attributes, sizeof(attributes));
            }
            D3D11_BOX box{0, 0, 0, GpuSurfaceLayout::kRowWords, layout.rows(), 1};
            context->UpdateSubresource(texture, 0, &box, words.data(), GpuSurfaceLayout::kRowWords * 4, 0);
            ++writes;
            return true;
        };
        for (unsigned round = 0; round < 3; ++round) { // the two shared textures in turn, and again
            auto frame = keep;
            assert(water.submit(color.Get(), depth.Get(), output.Get(), c, frame, 1, true, {}, nullptr, {}, &gpu));
            water.finish();
            assert(read() == reference);
        }
        assert(writes == 3);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        assert(read() == on);
        std::cout << "GPU-built frame triangles (shared texture, inactive slots) give the frame list's picture\n";
    }
    // Queue consecutive writes without readback synchronization. Each next
    // render must fence uploads/allocator reuse, and teardown must drain work.
    for (unsigned frame = 0; frame < 32; ++frame) {
        c.cameraPosition[0] = frame == 31 ? 0 : float(frame);
        clear(color.Get(),
              frame == 31 ? std::array<float, 4>{.2f, .2f, .2f, .5f} : std::array<float, 4>{.1f, .4f, .7f, .5f});
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    }
    assert(read() == on);
    // The asynchronous form: the pass thread may run several frames behind the D3D11 context, which waits for
    // each result on the GPU only. Inputs change between frames; the last frame's output must be exact.
    {
        auto models = std::make_shared<const gsr::SceneModels>();
        std::vector<gsr::surface::Triangle> frameTriangles;
        for (unsigned frame = 0; frame < 32; ++frame) {
            c.cameraPosition[0] = frame == 31 ? 0 : float(frame);
            clear(color.Get(),
                  frame == 31 ? std::array<float, 4>{.2f, .2f, .2f, .5f} : std::array<float, 4>{.1f, .4f, .7f, .5f});
            frameTriangles.assign(triangles.begin(), triangles.end());
            assert(water.submit(color.Get(), depth.Get(), output.Get(), c, frameTriangles, 1, true, {}, models));
            assert(frameTriangles.empty());
        }
        assert(read() == on);
        water.finish();
    }
    {
        gsr::surface::RayWater transient(device.Get(), context.Get());
        assert(transient.ready());
        assert(transient.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    }
    assert(read() == on);
    std::cout << "Queued camera/input updates and immediate renderer teardown preserve output\n";
    // Resident (static) world geometry keeps its acceleration structures across frames and is translated to the
    // camera by its instance transform. It must render exactly like the same triangles submitted per frame,
    // also when split between static and per-frame input and after the static base is rebased.
    {
        const std::span<const gsr::surface::Triangle> all(triangles);
        water.setStaticWorld(all, 1, 1);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, {}, 1, true));
        assert(read() == on);
        water.setStaticWorld(all.first(3), 2, 2);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(3), 1, true));
        assert(read() == on);
        c.cameraPosition[0] = 50000; // beyond the rebase distance: rebuilds around the new camera
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(3), 1, true));
        c.cameraPosition[0] = 0; // 50000 from the base again: rebased back to the camera
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(3), 1, true));
        assert(read() == on);
        // Further rebases build into the buffers of the rebuild before (GSR_RAY_REBASE_REUSE) once the GPU is done
        // with them; the picture stays the same every time.
        for (unsigned round = 0; round < 3; ++round) {
            c.cameraPosition[0] = 50000;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(3), 1, true));
            c.cameraPosition[0] = 0;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(3), 1, true));
            assert(read() == on);
        }
        water.setStaticWorld(all.first(5), 3, 3); // water triangle in the static part as well
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, all.subspan(5), 1, true));
        assert(read() == on);
        water.setStaticWorld({}, 0, 0);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        assert(read() == on);
    }
    std::cout << "Static world, static/per-frame split and rebase match per-frame submission\n";
    {
        using namespace gsr::surface;
        const std::span<const Triangle> all(triangles);
        auto unused = triangles[2];
        unused.shadowGeometry = false;
        const std::array<Triangle, 1> reconstructed{unused};
        gsr::SceneModels lighting;
        lighting.lighting.ambient[0] = lighting.lighting.ambient[1] = lighting.lighting.ambient[2] = .5f;
        RayOptions effects{true, true};
        effects.requireWaterCoverage = true;
        effects.materialReflections = true;
        water.setStaticWorld(all, 4, 4);
        clear(depth.Get(), {32.f / 200, 0, 0, 0});
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, {}, 1, true, {}, &lighting, effects));
        const auto dry = read();
        assert(dry != read(color.Get()));
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, reconstructed, 1, true, {}, &lighting, effects));
        assert(read() == dry);
        clear(depth.Get(), {.001f, 0, 0, 0});
        water.setStaticWorld({}, 0, 0);
        std::cout << "Dry ray lighting ignores reconstructed geometry without visible water\n";
    }
    // A broad water-scope draw can have cutout holes at the bank. Coverage must not shade the dry pixels behind it.
    {
        using namespace gsr::surface;
        auto coverage = std::vector<Triangle>(triangles.end() - 2, triangles.end());
        Texture cutout;
        cutout.pixels.resize(Texture::size * Texture::size);
        for (unsigned y = 0; y < Texture::size; ++y)
            for (unsigned x = 0; x < Texture::size; ++x)
                cutout.pixels[y * Texture::size + x] = x < Texture::size / 2 ? 0x00ffffff : 0x80ffffff;
        for (auto& piece : coverage) {
            piece.shadowGeometry = false;
            piece.texture = 0;
            piece.textureAlpha = piece.transparent = true;
            piece.alphaTest = 6;
            for (unsigned corner = 0; corner < 3; ++corner)
                piece.uv[corner][0] = .5f + piece.p[corner].x / 700.f;
        }
        RayOptions effects;
        effects.requireWaterCoverage = true;
        water.setStaticWorld(triangles, 5, 5);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, coverage, 1, false,
                            std::span<const Texture>(&cutout, 1), nullptr, effects));
        const auto masked = read(), original = read(color.Get());
        const auto pixel = [&](unsigned x) { return size_t(40 * w + x) * 4; };
        const auto dry = pixel(12), wet = pixel(51);
        assert(std::equal(masked.begin() + dry, masked.begin() + dry + 4, original.begin() + dry));
        assert(!std::equal(masked.begin() + wet, masked.begin() + wet + 3, original.begin() + wet));
        assert(masked[wet + 3] == original[wet + 3]);
        water.setStaticWorld({}, 0, 0);
        std::cout << "Alpha-tested water coverage keeps dry bank pixels unchanged\n";
    }
    // Issue #47: a water-scope layer drawn under a low bank fails the GS depth test there and leaves the bank dry,
    // while the native water plane (y = -20) lies above the bank (y = -50). Coverage must repeat that depth test.
    {
        using namespace gsr::surface;
        std::vector<Triangle> coverage;
        const auto layer = [&](float x0, float x1, float y) {
            Triangle t;
            t.water = true;
            t.shadowGeometry = false;
            t.p[0] = {x0, y, -1};
            t.p[1] = {x1, y, -1};
            t.p[2] = {x1, y, -1000};
            coverage.push_back(t);
            t.p[1] = {x1, y, -1000};
            t.p[2] = {x0, y, -1000};
            coverage.push_back(t);
        };
        layer(-1000, 0, -90); // hidden under the bank
        layer(0, 1000, -20);  // drawn over it
        bedDepth([](float ndcY, unsigned) { return ndcY < 0 ? -50.f / ndcY : 0.f; });
        RayOptions effects;
        effects.requireWaterCoverage = true;
        water.setStaticWorld(triangles, 6, 6);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, coverage, 1, false, {}, nullptr, effects));
        const auto masked = read(), original = read(color.Get());
        const auto pixel = [&](unsigned x) { return size_t(40 * w + x) * 4; };
        const auto dry = pixel(12), wet = pixel(51);
        assert(std::equal(masked.begin() + dry, masked.begin() + dry + 4, original.begin() + dry));
        assert(!std::equal(masked.begin() + wet, masked.begin() + wet + 3, original.begin() + wet));
        water.setStaticWorld({}, 0, 0);
        clear(depth.Get(), {.001f, 0, 0, 0});
        std::cout << "Water coverage hidden under a bank by the GS depth test keeps the bank dry\n";
    }
    // The water map (ray_water_tiles.h): composing the groups without water in a dispatch of their own changes no
    // pixel, for drawn water of any shape, near and far, under jitter and with soft shadows.
    {
        using namespace gsr::surface;
        gsr::SceneModels lights;
        lights.lighting.ambient[0] = lights.lighting.ambient[1] = lights.lighting.ambient[2] = .25f;
        gsr::SceneLight sun;
        sun.vector[1] = .6f;
        sun.vector[2] = -.8f;
        sun.color[0] = sun.color[1] = sun.color[2] = 1;
        lights.lighting.lights.push_back(sun);
        bedDepth([](float ndcY, unsigned) { return ndcY < 0 ? -50.f / ndcY : 0.f; });
        water.setStaticWorld(triangles, 7, 7);
        const auto before = c;
        unsigned state = 1, wet = 0, split = 0;
        const auto random = [&](float low, float high) {
            state = state * 1664525u + 1013904223u;
            return low + (high - low) * float(state >> 8) / 16777216.f;
        };
        for (unsigned round = 0; round < 48; ++round) {
            std::vector<Triangle> coverage;
            for (unsigned i = 0; i <= round % 5; ++i) {
                Triangle t;
                t.water = true;
                t.shadowGeometry = false;
                const float x = random(-300, 300), z = random(-600, 20), reach = random(4, round % 3 ? 60.f : 900.f);
                for (auto& p : t.p)
                    p = {x + random(-reach, reach), -20, z + random(-reach, reach)};
                coverage.push_back(t);
            }
            c.jitterPixels[0] = random(-.5f, .5f);
            c.jitterPixels[1] = random(-.5f, .5f);
            RayOptions effects{true, round % 2 != 0};
            effects.requireWaterCoverage = true;
            effects.materialReflections = round % 4 >= 2;
            effects.waterTiles = false;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, coverage, 1, true, {}, &lights, effects));
            assert(water.status().find("water in ") == std::string::npos);
            const auto whole = read();
            effects.waterTiles = true;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, coverage, 1, true, {}, &lights, effects));
            const auto at = water.status().find("water in ");
            assert(at != std::string::npos);
            unsigned marked = 0, groups = 0;
            assert(std::sscanf(water.status().c_str() + at, "water in %u of %u", &marked, &groups) == 2);
            assert(groups == ((w + 7) / 8) * ((h + 7) / 8));
            split += marked && marked < groups;
            assert(read() == whole);
            wet += whole != read(color.Get());
        }
        std::cout << "The water map changes no pixel: " << split << " split pictures, " << wet << " with effects\n";
        assert(split > 20 && wet > 20);
        c = before;
        water.setStaticWorld({}, 0, 0);
        clear(depth.Get(), {.001f, 0, 0, 0});
    }
    // Packing the frame triangles beside the models draws the same pictures as one after the other. Two renderers see
    // the same frames: buffers that grow and shrink, new poses, more and fewer models, moving texture slots, another
    // static world and another level.
    {
        using namespace gsr::surface;
        RayWater serial(device.Get(), context.Get()), parallel(device.Get(), context.Get());
        unsigned state = 7;
        const auto random = [&](float low, float high) {
            state = state * 1664525u + 1013904223u;
            return low + (high - low) * float(state >> 8) / 16777216.f;
        };
        uint64_t identity = 1000;
        const auto model = [&](uint64_t topology, unsigned count) {
            auto mesh = std::make_shared<gsr::SceneModelMesh>();
            mesh->identity = ++identity;
            mesh->topology = topology;
            mesh->triangles.resize(count);
            for (auto& t : mesh->triangles) {
                const float x = random(-40, 40), y = random(-20, 60), z = random(-40, 40);
                for (unsigned j = 0; j < 3; ++j) {
                    t.position[j][0] = x + random(-12, 12);
                    t.position[j][1] = y + random(-12, 12);
                    t.position[j][2] = z + random(-12, 12);
                    t.uv[j][0] = random(0, 1);
                    t.uv[j][1] = random(0, 1);
                }
                const unsigned pick = unsigned(random(0, 2.99f));
                t.material = pick < 2 ? pick : ~0u;
            }
            return mesh;
        };
        gsr::SceneModels scene;
        scene.lighting.ambient[0] = scene.lighting.ambient[1] = scene.lighting.ambient[2] = .25f;
        gsr::SceneLight sun;
        sun.vector[1] = .6f;
        sun.vector[2] = -.8f;
        sun.color[0] = sun.color[1] = sun.color[2] = 1;
        scene.lighting.lights.push_back(sun);
        for (unsigned i = 0; i < 2; ++i) {
            auto texture = std::make_shared<gsr::SceneModelTexture>();
            texture->identity = 500 + i;
            texture->pixels.assign(Texture::size * Texture::size, i ? 0x80402080u : 0x80a0c040u);
            scene.textures.push_back(texture);
        }
        std::vector<Texture> frameTextures(2);
        for (unsigned i = 0; i < 2; ++i) {
            frameTextures[i].identity = 600 + i;
            frameTextures[i].pixels.assign(Texture::size * Texture::size, i ? 0x80ffffffu : 0x80808080u);
        }
        bedDepth([](float ndcY, unsigned) { return ndcY < 0 ? -50.f / ndcY : 0.f; });
        const unsigned sizes[] = {12, 900, 40, 5000, 0, 4990, 20000, 3};
        unsigned distinct = 0;
        std::vector<uint16_t> last;
        for (unsigned frame = 0; frame < 64; ++frame) {
            if (frame % 16 == 0)
                for (auto* pass : {&serial, &parallel})
                    pass->setStaticWorld(triangles, 100 + frame, 100 + frame);
            if (frame == 32) {
                ++scene.level; // a new level drops every model cache
                scene.meshes.clear();
            }
            const size_t models = 1 + (frame * 5) % 9;
            while (scene.meshes.size() > models)
                scene.meshes.pop_back();
            while (scene.meshes.size() < models)
                scene.meshes.push_back(model(10 + scene.meshes.size(), 200 + 700 * unsigned(scene.meshes.size() % 3)));
            auto& posed = scene.meshes[frame % models]; // an animated model: a new pose of the same topology
            posed = model(posed->topology, unsigned(posed->triangles.size()));
            scene.instances.assign(models, {});
            for (size_t i = 0; i < models; ++i) {
                auto& instance = scene.instances[i];
                instance.mesh = uint32_t(i);
                instance.transform[0] = instance.transform[5] = instance.transform[10] = 1;
                instance.transform[3] = float(i) * 45 - 150;
                instance.transform[7] = -30;
                instance.transform[11] = -200 - float(frame % 7) * 10;
            }
            const std::span<const Texture> bound(frameTextures.data(), 1 + frame % 2);
            std::vector<Triangle> drawn(sizes[frame % 8]);
            for (auto& t : drawn) {
                const float x = random(-300, 300), y = random(-45, 80), z = random(-600, -60);
                for (auto& p : t.p)
                    p = {x + random(-9, 9), y + random(-9, 9), z + random(-9, 9)};
                t.water = random(0, 5) < 1;
                t.shadowGeometry = !t.water;
                t.texture = uint32_t(random(0, float(bound.size()) - .01f));
            }
            RayOptions effects{true, true};
            assert(serial.render(color.Get(), depth.Get(), output.Get(), c, drawn, 1, true, bound, &scene, effects));
            if (!serial.ready())
                std::cout << "frame " << frame << ": " << serial.status() << std::endl;
            assert(serial.ready() && serial.status().find("two threads") == std::string::npos);
            const auto expected = read();
            clear(output.Get(), {.9f, .1f, .2f, .5f});
            effects.parallelPack = true;
            assert(parallel.render(color.Get(), depth.Get(), output.Get(), c, drawn, 1, true, bound, &scene, effects));
            const bool both = parallel.status().find("two threads") != std::string::npos;
            if (!parallel.ready() || !both)
                std::cout << "frame " << frame << ": " << parallel.status() << std::endl;
            assert(parallel.ready() && both);
            assert(read() == expected);
            distinct += expected != last;
            last = expected;
        }
        std::cout << "Packing on two threads changes no pixel: " << distinct << " different pictures of 64\n";
        assert(distinct > 48);
        clear(depth.Get(), {.001f, 0, 0, 0});
    }
    // A water-scope pass reconstructed as fallback reflection geometry lies tilted through the water plane (its GS
    // depth scale differs). Rays leaving the surface must not reflect off it where it rises above the water.
    {
        const auto count = triangles.size();
        quad({-300, -24, -30}, {300, -24, -30}, {300, -14, -300}, {-300, -14, -300}, {0, 0, 0}, false);
        for (size_t i = count; i < triangles.size(); ++i)
            triangles[i].shadowGeometry = false;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        assert(read() == on);
        triangles.resize(count);
        std::cout << "Reconstructed water layers at the surface do not reflect\n";
    }
    unsigned changed = 0, waterPixels = 0;
    for (unsigned i = 0; i < w * h; ++i) {
        assert(on[i * 4 + 3] == 0x3800); // exact original 0.5 alpha
        bool differs = false;
        for (unsigned j = 0; j < 3; ++j) {
            assert((on[i * 4 + j] & 0x7c00) != 0x7c00);
            differs |= on[i * 4 + j] != off[i * 4 + j];
        }
        changed += differs;
        waterPixels += on[i * 4] != 0x3266; // half(0.2), source is unchanged above the water
        if (i / w < 25)
            assert(on[i * 4] == 0x3266 && on[i * 4 + 1] == 0x3266 && on[i * 4 + 2] == 0x3266);
    }
    std::cout << water.status() << "; reflection changed pixels=" << changed << " water pixels=" << waterPixels << '\n';
    assert(changed > 25 && waterPixels > 100);
    // Fading water coverage must converge to the already-shadowed scene.
    // Blending against the unlit input creates a bright seam at the bank.
    {
        gsr::SceneModels lights;
        lights.lighting.ambient[0] = lights.lighting.ambient[1] = lights.lighting.ambient[2] = .25f;
        gsr::SceneLight sun;
        sun.vector[1] = .6f;
        sun.vector[2] = -.8f;
        sun.color[0] = sun.color[1] = sun.color[2] = 1;
        lights.lighting.lights.push_back(sun);
        const gsr::surface::RayOptions effects{true, true};
        auto withOpacity = [&](float alpha) {
            for (auto& tri : triangles)
                if (tri.water)
                    for (auto& a : tri.opacity)
                        a = alpha;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &lights, effects));
            return read();
        };
        auto zero = withOpacity(0), faint = withOpacity(.001f);
        const unsigned pixel = (40 * w + 32) * 4;
        auto value = [](uint16_t bits) {
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - 25 + ((bits & 0x7c00) ? 0 : 1));
        };
        assert(value(zero[pixel]) < .18f);
        assert(std::abs(value(faint[pixel]) - value(zero[pixel])) < .001f);
        assert(faint[pixel + 3] == zero[pixel + 3]);
        for (auto& tri : triangles)
            if (tri.water)
                for (auto& a : tri.opacity)
                    a = 1;
        std::cout << "Water coverage preserves shadow continuity at bank edges\n";
    }
    // Shallow water keeps its Fresnel reflection once the intersection spans
    // a pixel. A fixed world-space coverage fade creates a dark shoreline band.
    // The probe is inside the old 96-unit band (80 units along the ray) but
    // 40 units deep vertically, past the shoreline foam line.
    {
        const unsigned row = 50;
        const float slope = 2 * (row + .5f) / 64 - 1, waterZ = 20.f / slope;
        clear(depth.Get(), {32.f / (waterZ + 80.f / std::sqrt(1 + slope * slope)), 0, 0, 0});
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false));
        auto shallowOff = read();
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
        auto shallowOn = read();
        auto value = [](uint16_t bits) {
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - 25 + ((bits & 0x7c00) ? 0 : 1));
        };
        const unsigned pixel = (row * w + 32) * 4;
        const float deep = std::abs(value(on[pixel]) - value(off[pixel]));
        const float shallow = std::abs(value(shallowOn[pixel]) - value(shallowOff[pixel]));
        assert(deep > .01f && shallow > deep * .8f);
        assert(shallowOn[pixel + 3] == 0x3800);
        // Water about 1 cm deep at the bank forms bright foam patches.
        const float bankZ = 20.f / ((40.5f / 64) * 2 - 1);
        clear(depth.Get(), {32.f / (bankZ + 20), 0, 0, 0});
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false));
        auto bank = read();
        unsigned foamPixels = 0;
        for (unsigned x = 8; x < w - 8; ++x) {
            const unsigned i = (40 * w + x) * 4;
            foamPixels += value(bank[i]) > value(off[i]) + .05f;
            assert(bank[i + 3] == 0x3800);
        }
        assert(foamPixels * 4 > w - 16);
        clear(depth.Get(), {.001f, 0, 0, 0});
        std::cout << "Shallow shoreline retains reflection beyond subpixel intersection\n";
    }
    c.jitterPixels[0] = 1;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    auto shifted = read();
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x + 1 < w; ++x)
            for (unsigned j = 0; j < 4; ++j)
                assert(on[(y * w + x) * 4 + j] == shifted[(y * w + x + 1) * 4 + j]);
    c.jitterPixels[0] = 0;
    for (auto& triangle : triangles)
        if (triangle.water)
            for (auto& opacity : triangle.opacity)
                opacity = 0;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    auto transparent = read();
    for (unsigned i = 0; i < w * h; ++i)
        for (unsigned j = 0; j < 3; ++j)
            assert(transparent[i * 4 + j] == 0x3266);
    for (auto& triangle : triangles)
        for (auto& opacity : triangle.opacity)
            opacity = 1;
    clear(depth.Get(), {1, 0, 0, 0});
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    auto occluded = read();
    for (unsigned i = 0; i < w * h; ++i)
        for (unsigned j = 0; j < 3; ++j)
            assert(occluded[i * 4 + j] == 0x3266);
    on = occluded;
    triangles.resize(4);
    assert(!water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    assert(read() == on);
    // Cold-start reflection: the entire reflector is above the pitched main
    // camera's frustum. No prior view, image cache or screen radiance exists.
    clear(depth.Get(), {.001f, 0, 0, 0});
    c.cameraForward[1] = -.70710678f;
    c.cameraForward[2] = -.70710678f;
    c.cameraUp[1] = .70710678f;
    c.cameraUp[2] = -.70710678f;
    triangles.clear();
    quad({-1000, 250, -400}, {1000, 250, -400}, {1000, 1200, -400}, {-1000, 1200, -400}, {1, 1, 1}, false);
    quad({-800, -100, -40}, {800, -100, -40}, {800, -100, -800}, {-800, -100, -800}, {.2f, .3f, .4f}, true);
    for (unsigned i = 0; i < 2; ++i) {
        triangles[i].texture = 0;
        for (unsigned j = 0; j < 3; ++j) {
            triangles[i].uv[j][0] = (triangles[i].p[j].x + 1000) / 2000;
            triangles[i].uv[j][1] = (triangles[i].p[j].y - 250) / 950;
        }
    }
    gsr::surface::Texture pattern;
    pattern.pixels.resize(pattern.size * pattern.size);
    for (unsigned y = 0; y < pattern.size; ++y)
        for (unsigned x = 0; x < pattern.size; ++x)
            pattern.pixels[y * pattern.size + x] = ((x / 16 + y / 16) & 1) ? 0xffe02020u : 0xff2020e0u;
    const std::array textures{pattern};
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures));
    auto cold = read();
    // Reconstructed opaque geometry is excluded from receiver/shadow queries,
    // but remains visible to water reflections even when the whole batch is excluded.
    for (auto& triangle : triangles)
        if (!triangle.water)
            triangle.shadowGeometry = false;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures));
    assert(read() == cold);
    for (auto& triangle : triangles)
        triangle.shadowGeometry = true;
    // The native CPU water path can submit a different GS Z scale. A coverage
    // triangle at half the distance must not move the real reflecting surface.
    const auto nativeCount = triangles.size();
    for (unsigned i = 2; i < nativeCount; ++i) {
        auto coverage = triangles[i];
        coverage.shadowGeometry = false;
        for (auto& p : coverage.p) {
            p.x *= .5f;
            p.y *= .5f;
            p.z *= .5f;
        }
        triangles.push_back(coverage);
    }
    const gsr::surface::RayOptions coveredWater{true, false, nullptr, true};
    assert(
        water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures, nullptr, coveredWater));
    assert(read() == cold);
    // Native water is blended layers: the surface plus faint overlay passes, whose CPU-clipped coverage may land
    // nearer than the surface layer's. A nearer faint overlay must not replace the surface's opacity (on the Surdana
    // pond that stamped hard-edged, half-faded regions wherever the nearest layer changed).
    {
        const auto surfaceCount = triangles.size();
        for (size_t i = nativeCount; i < surfaceCount; ++i)
            for (auto& a : triangles[i].opacity)
                a = .85f;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures, nullptr,
                            coveredWater));
        const auto surfaceOnly = read();
        for (size_t i = nativeCount; i < surfaceCount; ++i) {
            auto overlay = triangles[i];
            for (auto& p : overlay.p) {
                p.x *= .8f;
                p.y *= .8f;
                p.z *= .8f;
            }
            for (auto& a : overlay.opacity)
                a = .38f;
            triangles.push_back(overlay);
        }
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures, nullptr,
                            coveredWater));
        assert(read() == surfaceOnly);
        triangles.resize(surfaceCount);
        for (size_t i = nativeCount; i < surfaceCount; ++i)
            for (auto& a : triangles[i].opacity)
                a = 1;
        std::cout << "Faint water overlay layers keep the surface layer's coverage opacity\n";
    }
    triangles.resize(nativeCount);
    assert(
        water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures, nullptr, coveredWater));
    auto hiddenWater = read();
    for (unsigned i = 0; i < w * h; ++i)
        assert(hiddenWater[i * 4] == 0x3266);
    for (unsigned i = 0; i < 2; ++i)
        triangles[i].texture = ~0u;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures));
    auto untextured = read();
    triangles.erase(triangles.begin(), triangles.begin() + 2);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true));
    auto missing = read();
    unsigned coldHits = 0, textureDetail = 0;
    for (unsigned i = 0; i < w * h; ++i) {
        coldHits += cold[i * 4] != missing[i * 4] || cold[i * 4 + 2] != missing[i * 4 + 2];
        textureDetail += cold[i * 4] != untextured[i * 4] || cold[i * 4 + 2] != untextured[i * 4 + 2];
    }
    assert(coldHits > 25 && textureDetail > 25);
    std::cout << "Cold off-frustum geometry affected " << coldHits << " pixels; actual material texture affected "
              << textureDetail << " pixels\n";
    // Instanced, never-submitted native props must equal the explicit geometry
    // result, including the material-base offset after the water BLAS.
    gsr::SceneModels models;
    auto model = std::make_shared<gsr::SceneModelMesh>();
    model->identity = 123;
    const P corners[4] = {{-1000, -475, 0}, {1000, -475, 0}, {1000, 475, 0}, {-1000, 475, 0}};
    const unsigned indices[2][3] = {{0, 1, 2}, {0, 2, 3}};
    for (const auto& face : indices) {
        gsr::SceneModelTriangle t;
        t.material = 0;
        for (unsigned j = 0; j < 3; ++j) {
            const auto p = corners[face[j]];
            t.position[j][0] = p.x;
            t.position[j][1] = p.y;
            t.position[j][2] = p.z;
            t.uv[j][0] = (p.x + 1000) / 2000;
            t.uv[j][1] = (p.y + 475) / 950;
        }
        model->triangles.push_back(t);
    }
    auto nativePattern = std::make_shared<gsr::SceneModelTexture>();
    nativePattern->pixels = pattern.pixels;
    for (auto& pixel : nativePattern->pixels)
        pixel = (pixel & 0xffffff) | 0x80000000;
    models.meshes.push_back(model);
    models.textures.push_back(nativePattern);
    gsr::SceneModelInstance instance;
    instance.transform[0] = instance.transform[5] = instance.transform[10] = 1;
    instance.transform[7] = 725;
    instance.transform[11] = -400;
    models.instances.push_back(instance);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto instanced = read();
    assert(instanced == cold);
    // A fresh immutable capture of the same pose must preserve the complete image.
    models.meshes[0] = std::make_shared<gsr::SceneModelMesh>(*model);
    assert(models.meshes[0] != model);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == instanced);
    // Mesh identity is a lookup key, not proof that its BLAS still matches a newly published pose/resource.
    // Keep the key alive continuously so end-of-pass cache pruning cannot hide a stale acceleration structure.
    {
        auto movedMesh = std::make_shared<gsr::SceneModelMesh>(*model);
        for (auto& tri : movedMesh->triangles)
            for (auto& position : tri.position)
                position[0] += 100000;
        models.meshes[0] = movedMesh;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == missing);
        models.meshes[0] = model;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == instanced);
        // Repeat through the deformable BLAS pool and across a level namespace change with the same IDs/counts.
        auto posed = std::make_shared<gsr::SceneModelMesh>(*model);
        posed->topology = 77;
        models.meshes[0] = posed;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == instanced);
        movedMesh = std::make_shared<gsr::SceneModelMesh>(*movedMesh);
        movedMesh->topology = posed->topology;
        models.meshes[0] = movedMesh;
        ++models.level;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == missing);
        models.meshes[0] = posed;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == instanced);
        // Same topology/count in another level can have different positional seams. Compare its warm cache
        // against independent per-mesh welding, under directional lighting that exposes wrong smooth normals.
        auto splitSeam = std::make_shared<gsr::SceneModelMesh>(*posed);
        for (auto& position : splitSeam->triangles[1].position) {
            position[0] += 300;
            position[2] = position[1] * .5f;
        }
        models.meshes[0] = splitSeam;
        ++models.level;
        for (float& channel : models.lighting.ambient)
            channel = .5f;
        gsr::SceneLight seamLight;
        seamLight.vector[2] = 1;
        for (float& channel : seamLight.color)
            channel = .5f;
        models.lighting.lights.push_back(seamLight);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        const auto levelSeam = read();
        auto independentSeam = std::make_shared<gsr::SceneModelMesh>(*splitSeam);
        independentSeam->identity = 987654;
        independentSeam->topology = 0;
        models.meshes[0] = independentSeam;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == levelSeam);
        models.lighting = {};
        models.meshes[0] = model;
        models.level = 0;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
        assert(read() == instanced);
        std::cout << "Reused mesh IDs rebuild changed BLAS geometry within and across level namespaces\n";
    }
    models.instances[0].nativeShadow = true;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == cold); // native shadow ownership must not remove the reflector
    models.instances[0].nativeShadow = false;
    // Native lights stand in for a native model's GS vertex colour, so they modulate the texel before it is
    // linearised: an ambient-lit model reflects exactly like the same surface with that vertex colour.
    {
        gsr::SceneModels lit = models;
        lit.lighting.ambient[0] = lit.lighting.ambient[1] = lit.lighting.ambient[2] = .5f;
        gsr::SceneLight behind; // faces away from the reflector and the water: ambient only
        behind.vector[2] = -1;
        behind.color[0] = behind.color[1] = behind.color[2] = 1;
        lit.lighting.lights.push_back(behind);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &lit));
        const auto litModel = read();
        assert(litModel != cold);
        gsr::SceneModels lightsOnly;
        lightsOnly.lighting = lit.lighting;
        const auto waterOnly = triangles;
        triangles.clear();
        quad({-1000, 250, -400}, {1000, 250, -400}, {1000, 1200, -400}, {-1000, 1200, -400}, {.5f, .5f, .5f}, false);
        for (auto& t : triangles) {
            t.texture = 0;
            for (unsigned j = 0; j < 3; ++j) {
                t.uv[j][0] = (t.p[j].x + 1000) / 2000;
                t.uv[j][1] = (t.p[j].y - 250) / 950;
            }
        }
        triangles.insert(triangles.end(), waterOnly.begin(), waterOnly.end());
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, textures, &lightsOnly));
        assert(read() == litModel);
        triangles = waterOnly;
        std::cout << "Native model lighting modulates the texel like a GS vertex colour\n";
    }
    // Animated poses: a new identity with the same topology refits the previous pose's BLAS in place. Moving the
    // pose away and back must reproduce the freshly built result exactly.
    {
        gsr::SceneModels posed = models;
        const auto pose = [&](uint64_t identity, float shift) {
            auto mesh = std::make_shared<gsr::SceneModelMesh>(*model);
            mesh->identity = identity;
            mesh->topology = 77;
            for (auto& t : mesh->triangles)
                for (auto& p : t.position)
                    p[0] += shift;
            posed.meshes[0] = mesh;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &posed));
            return read();
        };
        assert(pose(300, 0) == cold);
        assert(pose(301, 1500) != cold);
        assert(pose(302, 0) == cold);
        water.finish();
        const auto status = water.status();
        assert(status.find(" 2 model BLAS refits") != std::string::npos);
        // A broken pose (one corner flung across the level) is screened: the stretched triangle is left out and the
        // slot is rebuilt instead of refitted, and the next sane pose is rebuilt again (its build had a hole).
        {
            auto broken = std::make_shared<gsr::SceneModelMesh>(*model);
            broken->identity = 303;
            broken->topology = 77;
            broken->triangles[0].position[1][0] = 400000;
            broken->triangles[0].position[1][2] = -300000;
            posed.meshes[0] = broken;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &posed));
            read();
        }
        assert(pose(304, 0) == cold);
        water.finish();
        const auto screened = water.status();
        assert(screened.find(" 2 model BLAS refits (2 rebuilt for a changed shape, 1 stretched triangles left out)") !=
               std::string::npos);
    }
    // Add an opaque blue surface behind an alpha-tested front prop. Cutout
    // texels must let rays reach that surface, rather than acting as solid cards.
    auto back = std::make_shared<gsr::SceneModelMesh>(*model);
    back->identity = 124;
    for (auto& t : back->triangles)
        t.material = 1;
    auto blue = std::make_shared<gsr::SceneModelTexture>();
    blue->pixels.assign(128 * 128, 0x80f02020);
    models.meshes.push_back(back);
    models.textures.push_back(blue);
    instance.mesh = 1;
    instance.transform[11] = -600;
    models.instances.push_back(instance);
    nativePattern->flags = 8;
    for (unsigned y = 0; y < 128; ++y)
        for (unsigned x = 0; x < 64; ++x)
            nativePattern->pixels[y * 128 + x] &= 0xffffff;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto cutout = read();
    unsigned holes = 0;
    for (unsigned i = 0; i < w * h; ++i) {
        holes += cutout[i * 4] != instanced[i * 4] || cutout[i * 4 + 2] != instanced[i * 4 + 2];
        assert(cutout[i * 4 + 3] == 0x3800);
    }
    assert(holes > 25);
    // The cutout selector stays unchanged while the immutable texture's
    // coverage changes. The material cache must acquire and revoke its proof.
    auto coveredPattern = std::make_shared<gsr::SceneModelTexture>(*nativePattern);
    for (auto& pixel : coveredPattern->pixels)
        pixel |= 0x80000000;
    models.textures[0] = coveredPattern;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() != cutout);
    models.textures[0] = nativePattern;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == cutout);
    nativePattern->flags = 0x10000;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == cutout);
    // A half-transparent surface has a distinct result from opaque/cutout;
    // moving its instance must retire its old world-space contribution.
    nativePattern->flags = 0x80000;
    for (auto& pixel : nativePattern->pixels)
        pixel = (pixel & 0xffffff) | 0x40000000;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto layered = read();
    assert(layered != cutout && layered != instanced);
    models.instances[0].opacity = .5f;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto faded = read();
    assert(faded != layered);
    models.instances[0].opacity = 1;
    models.instances[0].transform[3] = 100000;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto moved = read();
    assert(moved != layered);
    // Fully faded instances must not consume the four reflection layers and
    // hide a visible prop behind them. Include a fade rounded to zero by the
    // native instance-opacity packing as well as exact zero.
    models.instances[0].transform[3] = 0;
    models.instances[0].opacity = 0;
    for (unsigned i = 0; i < 5; ++i) {
        auto invisible = models.instances[0];
        invisible.transform[11] -= float(i * 8);
        invisible.opacity = i == 4 ? .01f : 0;
        models.instances.push_back(invisible);
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == moved);
    models = {};
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == missing);
    std::cout
        << "Instanced cold geometry exactly matches explicit triangles; " << holes
        << " pixels changed through alpha holes; layered transparency, moving instances and scene retirement passed\n";
    std::cout << "DXR intersections, reflection contribution, jitter alignment, native occlusion, sky rejection, "
                 "finite RGB, alpha and no-water preservation passed\n";
    // Land-only shadows: a cold occluder casts onto the reconstructed depth
    // receiver even when no water or DLSS features exist.
    c.cameraForward[1] = 0;
    c.cameraForward[2] = -1;
    c.cameraUp[1] = 1;
    c.cameraUp[2] = 0;
    clear(depth.Get(), {.1f, 0, 0, 0});
    triangles.clear();
    quad({-1000, -1000, -320}, {1000, -1000, -320}, {1000, 1000, -320}, {-1000, 1000, -320}, {.2f, .2f, .2f}, false);
    quad({-80, -80, -200}, {80, -80, -200}, {80, 80, -200}, {-80, 80, -200}, {.5f, .5f, .5f}, false);
    models = {};
    models.lighting.ambient[0] = models.lighting.ambient[1] = models.lighting.ambient[2] = .25f;
    gsr::SceneLight sun;
    sun.vector[2] = 1;
    sun.color[0] = sun.color[1] = sun.color[2] = 1;
    models.lighting.lights.push_back(sun);
    const gsr::surface::RayOptions shadows{false, true};
    // A fully blocked sun with .25 ambient and 1 direct retains 20% native ambient and about 31% indirect fill.
    // This is a display-space multiplier. Applying it to linear radiance would wash out the shadow.
    // Put the blocker beyond AO reach and behind the camera so neither AO nor receiver matching changes it.
    {
        const auto saved = triangles;
        triangles.resize(2);
        quad({-1000, -1000, 400}, {1000, -1000, 400}, {1000, 1000, 400}, {-1000, 1000, 400}, {.5f, .5f, .5f}, false);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
        const auto blocked = read();
        const auto bits = blocked[((h / 2) * w + w / 2) * 4];
        const float displayed = std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                                           int((bits >> 10) & 31) - ((bits & 0x7c00) ? 25 : 24));
        assert(std::abs(displayed - .10272f) < .001f);
        // The raster already mixed distance fog into the colour. A shadow darkens the surface's share alone, so it
        // fades with the surface and is gone where only fog is left (dark patches on far mountains, issue #8).
        auto fogged = [&](float start, float inverseLength) {
            auto options = shadows;
            options.fog = {{.3f, .3f, .3f}, start, inverseLength};
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, options));
            const auto bits = read()[((h / 2) * w + w / 2) * 4];
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - ((bits & 0x7c00) ? 25 : 24));
        };
        const float beforeFog = fogged(400, .01f), halfFog = fogged(220, .005f), fullFog = fogged(100, .01f);
        std::cout << "Blocked sun in fog: before it " << beforeFog << ", half " << halfFog << ", full " << fullFog
                  << "\n";
        assert(std::abs(beforeFog - displayed) < .0005f);
        assert(std::abs(halfFog - (.05f * displayed / .2f + .15f)) < .001f);
        assert(std::abs(fullFog - .2f) < .001f);
        // Sun occluders fade out from 8 m to 16 m (4000-8000 units): the native lighting the levels were authored
        // with ignores occlusion, so far cliffs must not put a lit valley floor into full shadow (GitHub issue 1).
        auto sunBlockerAt = [&](float z) {
            triangles.resize(2);
            quad({-1000, -1000, z}, {1000, -1000, z}, {1000, 1000, z}, {-1000, 1000, z}, {.5f, .5f, .5f}, false);
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
            const auto bits = read()[((h / 2) * w + w / 2) * 4];
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - ((bits & 0x7c00) ? 25 : 24));
        };
        const float nearSun = sunBlockerAt(-320 + 3500), fading = sunBlockerAt(-320 + 6000),
                    farSun = sunBlockerAt(-320 + 9000);
        assert(std::abs(nearSun - displayed) < .001f);
        assert(fading > nearSun + .01f && fading < .2f - .01f);
        assert(std::abs(farSun - .2f) < .001f);
        triangles = saved;
        std::cout << "Blocked native sun retains indirect fill in display space; far sun occluders fade out (near "
                  << nearSun << ", 12 m " << fading << ", 18 m " << farSun << ")\n";
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    auto shadowed = read();
    unsigned shadowPixels = 0;
    for (unsigned i = 0; i < w * h; ++i) {
        shadowPixels += shadowed[i * 4] < 0x3266;
        assert(shadowed[i * 4 + 3] == 0x3800);
        assert((shadowed[i * 4] & 0x7c00) != 0x7c00);
    }
    assert(shadowPixels > 25 && shadowPixels < w * h / 2);
    for (unsigned t = 2; t < triangles.size(); ++t)
        for (auto& p : triangles[t].p)
            p.x += 10000;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    auto noShadow = read();
    for (unsigned i = 0; i < w * h; ++i)
        assert(noShadow[i * 4] == 0x3266 && noShadow[i * 4 + 3] == 0x3800);
    // The native underwater tint is a 12-triangle box drawn around the camera (faces about 4096 units out). It is
    // not world geometry: it must not put every receiver inside it in shadow. A slightly off-centre camera, as the
    // native box trails the view, must not matter.
    {
        gsr::SceneModels shell = models;
        auto box = std::make_shared<gsr::SceneModelMesh>();
        box->identity = 900;
        const float e[3] = {5120, 4096, 5120};
        for (unsigned axis = 0; axis < 3; ++axis)
            for (float side : {-1.f, 1.f}) {
                const unsigned u = (axis + 1) % 3, v = (axis + 2) % 3;
                float q[4][3];
                for (unsigned k = 0; k < 4; ++k) {
                    q[k][axis] = side * e[axis];
                    q[k][u] = (k == 1 || k == 2) ? e[u] : -e[u];
                    q[k][v] = k >= 2 ? e[v] : -e[v];
                }
                for (const auto& face : {std::array<unsigned, 3>{0, 1, 2}, std::array<unsigned, 3>{0, 2, 3}}) {
                    gsr::SceneModelTriangle t;
                    for (unsigned j = 0; j < 3; ++j)
                        std::copy(q[face[j]], q[face[j]] + 3, t.position[j]);
                    box->triangles.push_back(t);
                }
            }
        shell.meshes.push_back(box);
        gsr::SceneModelInstance around;
        around.mesh = uint32_t(shell.meshes.size() - 1);
        around.transform[0] = around.transform[5] = around.transform[10] = 1;
        around.transform[3] = 103;
        around.transform[7] = 4;
        shell.instances.push_back(around);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &shell, shadows));
        assert(read() == noShadow);
        std::cout << "Camera-enclosing effect shell casts no shadow\n";
        // The native sky barrels are open rings centred on the camera (radius about 5000, starting above it).
        // They do not enclose the camera vertically, but they are not world geometry either.
        auto ring = std::make_shared<gsr::SceneModelMesh>();
        ring->identity = 901;
        constexpr unsigned kSegments = 16;
        for (unsigned i = 0; i < kSegments; ++i) {
            const float a0 = 6.2831853f * i / kSegments, a1 = 6.2831853f * (i + 1) / kSegments;
            const float q[4][3] = {{5000 * std::cos(a0), 200, 5000 * std::sin(a0)},
                                   {5000 * std::cos(a1), 200, 5000 * std::sin(a1)},
                                   {5000 * std::cos(a1), 9600, 5000 * std::sin(a1)},
                                   {5000 * std::cos(a0), 9600, 5000 * std::sin(a0)}};
            for (const auto& face : {std::array<unsigned, 3>{0, 1, 2}, std::array<unsigned, 3>{0, 2, 3}}) {
                gsr::SceneModelTriangle t;
                for (unsigned j = 0; j < 3; ++j)
                    std::copy(q[face[j]], q[face[j]] + 3, t.position[j]);
                ring->triangles.push_back(t);
            }
        }
        shell.instances.back().mesh = uint32_t(shell.meshes.size());
        shell.instances.back().transform[3] = 60;
        shell.instances.back().transform[7] = 0;
        shell.instances.back().transform[11] = -40;
        shell.meshes.push_back(ring);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &shell, shadows));
        assert(read() == noShadow);
        std::cout << "Camera-anchored open sky ring casts no shadow\n";
    }
    for (unsigned t = 2; t < triangles.size(); ++t)
        for (auto& p : triangles[t].p)
            p.x -= 10000;
    // Terrain LOD/depth mismatch must fade the receiver shadow before the
    // search interval ends, while aligned geometry keeps its full shadow.
    {
        auto atDepth = [&](float z) {
            clear(depth.Get(), {32.f / z, 0, 0, 0});
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
            return read();
        };
        auto mid = atDepth(336), inside = atDepth(351.9f), outside = atDepth(352.1f);
        const unsigned pixel = (32 * w + 32) * 4;
        assert(shadowed[pixel] < mid[pixel] && mid[pixel] < outside[pixel]);
        auto value = [](uint16_t bits) {
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - 25 + ((bits & 0x7c00) ? 0 : 1));
        };
        assert(std::abs(value(inside[pixel]) - value(outside[pixel])) < .001f);
        assert(inside[pixel + 3] == 0x3800 && outside[pixel + 3] == 0x3800);
        clear(depth.Get(), {.1f, 0, 0, 0});
        std::cout << "Terrain receiver mismatch fades continuously; aligned shadows preserved\n";
    }
    // Alpha cutouts must cast their silhouette, not a solid card. A transparent
    // texel contributes no shadow, and fractional native opacity transmits light.
    gsr::surface::Texture shadowTexture;
    shadowTexture.pixels.assign(128 * 128, 0x00ffffff);
    for (unsigned t = 2; t < triangles.size(); ++t) {
        auto& tri = triangles[t];
        tri.texture = 0;
        tri.textureAlpha = true;
        tri.alphaTest = 6;
        for (unsigned j = 0; j < 3; ++j) {
            tri.uv[j][0] = (tri.p[j].x + 80) / 160;
            tri.uv[j][1] = (tri.p[j].y + 80) / 160;
        }
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {&shadowTexture, 1}, &models,
                        shadows));
    assert(read() == noShadow);
    for (unsigned y = 0; y < 128; ++y)
        for (unsigned x = 64; x < 128; ++x)
            shadowTexture.pixels[y * 128 + x] = 0x80ffffff;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {&shadowTexture, 1}, &models,
                        shadows));
    auto leafShadow = read();
    unsigned leafPixels = 0;
    for (unsigned i = 0; i < w * h; ++i)
        leafPixels += leafShadow[i * 4] < 0x3266;
    assert(leafPixels > 25 && leafPixels + 25 < shadowPixels);
    // Accepted opaque hits have opacity one for every comparison selector,
    // including EQUAL 0, which accepts the texture's zero-alpha texels.
    for (const auto selector : {7u, 5u, 4u, 0u}) {
        for (unsigned t = 2; t < triangles.size(); ++t) {
            triangles[t].alphaTest = selector;
            triangles[t].alphaReference = selector == 5 ? 1.f : 0.f;
        }
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {&shadowTexture, 1},
                            &models, shadows));
        const auto result = read();
        if (selector == 7 || selector == 5)
            assert(result == leafShadow);
        else if (selector == 0)
            assert(result == noShadow);
        else
            assert(result != leafShadow && result != noShadow);
    }
    std::cout << "Accepted opaque hits retain GREATER/GEQUAL/NOTEQUAL/EQUAL/NEVER cutout selectors\n";
    for (unsigned t = 2; t < triangles.size(); ++t) {
        auto& tri = triangles[t];
        tri.texture = ~0u;
        tri.textureAlpha = false;
        tri.alphaTest = 1;
        tri.transparent = true;
        for (auto& opacity : tri.opacity)
            opacity = .5f;
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    auto transmitted = read();
    for (unsigned i = 0; i < w * h; ++i)
        if (shadowed[i * 4] < noShadow[i * 4])
            assert(transmitted[i * 4] > shadowed[i * 4] && transmitted[i * 4] < noShadow[i * 4]);
    for (unsigned t = 2; t < triangles.size(); ++t) {
        triangles[t].shadowGeometry = false;
        triangles[t].transparent = false;
        for (auto& opacity : triangles[t].opacity)
            opacity = 1;
    }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    assert(read() == noShadow);
    for (unsigned t = 2; t < triangles.size(); ++t)
        triangles[t].shadowGeometry = true;
    models.lighting.lights[0].type = gsr::SceneLight::Point;
    models.lighting.lights[0].vector[2] = -100;
    models.lighting.lights[0].radiusSquared = 500 * 500;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    assert(read() != noShadow);
    // Blockers beyond a finite point light cannot cast onto this receiver
    // (and are out of ambient-occlusion reach, 820 units from it).
    for (unsigned t = 2; t < triangles.size(); ++t)
        for (auto& p : triangles[t].p)
            p.z = 500;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    assert(read() == noShadow);
    {
        // Keep the blocker plane at the same distance but move its model origin away from the light.
        // At the emitter it is the light's fixture. With an independent origin it still casts a shadow.
        auto torch = models;
        std::fill(std::begin(torch.lighting.ambient), std::end(torch.lighting.ambient), 0.f);
        torch.lighting.lights[0].vector[2] = 300;
        torch.lighting.lights[0].radiusSquared = 1000 * 1000;
        auto fixture = std::make_shared<gsr::SceneModelMesh>();
        fixture->identity = 0xfac71e;
        gsr::SceneModelTriangle panel;
        const float points[3][3]{{-250, -400, -250}, {250, -400, 150}, {0, 400, -50}};
        std::memcpy(panel.position, points, sizeof(points));
        fixture->triangles.push_back(panel);
        gsr::SceneModelInstance fixtureInstance;
        fixtureInstance.mesh = uint32_t(torch.meshes.size());
        fixtureInstance.object = 1;
        fixtureInstance.transform[0] = fixtureInstance.transform[5] = fixtureInstance.transform[10] = 1;
        fixtureInstance.transform[11] = 300;
        torch.meshes.push_back(fixture);
        torch.instances.push_back(fixtureInstance);
        const unsigned pixel = (32 * w + 32) * 4;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &torch, shadows));
        assert(read()[pixel] == noShadow[pixel]);
        torch.instances.back().transform[7] = 170;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &torch, shadows));
        assert(read()[pixel] < noShadow[pixel]);
    }
    clear(depth.Get(), {0, 0, 0, 0});
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
    assert(read() == noShadow);
    std::cout << "Land-only native directional shadows affected " << shadowPixels
              << " pixels; moving blockers, finite point-light distance, sky and original alpha passed\n";
    // Ambient occlusion: with the sun behind the receiver only the native
    // ambient term lights it. A nearby blocker darkens it; open ground and a
    // blocker beyond the occlusion reach leave the image exactly unchanged.
    {
        clear(depth.Get(), {.1f, 0, 0, 0});
        auto& away = models.lighting.lights[0];
        away.type = gsr::SceneLight::Directional;
        away.vector[0] = away.vector[1] = 0;
        away.vector[2] = -1;
        auto blockerAt = [&](float z) {
            for (unsigned t = 2; t < triangles.size(); ++t)
                for (auto& p : triangles[t].p)
                    p.z = z;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
            return read();
        };
        auto open = blockerAt(500), nearby = blockerAt(-170);
        unsigned occluded = 0;
        for (unsigned i = 0; i < w * h; ++i) {
            assert(open[i * 4] == 0x3266 && open[i * 4 + 3] == 0x3800);
            assert(nearby[i * 4] <= open[i * 4] && nearby[i * 4 + 3] == 0x3800);
            occluded += nearby[i * 4] < open[i * 4];
        }
        const unsigned centre = (32 * w + 32) * 4;
        assert(nearby[centre] < open[centre] && occluded > 25);
        std::cout << "Ambient occlusion darkened " << occluded << " pixels; open ground unchanged\n";
        // Removing a sun behind the receiver cannot remove ambient occlusion: an ambient-only native scene
        // has exactly the same illumination and must produce exactly the same contact shading.
        auto ambientOnly = models;
        ambientOnly.lighting.lights.clear();
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &ambientOnly, shadows));
        assert(read() == nearby);
        std::cout << "Ambient-only native lighting retains identical contact occlusion\n";
        auto noAmbient = models;
        std::fill(std::begin(noAmbient.lighting.ambient), std::end(noAmbient.lighting.ambient), 0.f);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &noAmbient, shadows));
        assert(read() == open);
        auto redAmbient = noAmbient;
        redAmbient.lighting.ambient[0] = models.lighting.ambient[0];
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &redAmbient, shadows));
        const auto redOnly = read();
        assert(redOnly[centre] == nearby[centre] && redOnly[centre + 1] == open[centre + 1] &&
               redOnly[centre + 2] == open[centre + 2]);
        std::cout << "Zero ambient adds no occlusion; one positive ambient channel retains its contact shading\n";
        // A shallow terrain crease (25 degrees) is one smoothly lit surface: neither face may occlude
        // the other, or ambient occlusion draws dark lines along triangle edges.
        triangles.clear();
        quad({-1000, -1000, -320}, {0, -1000, -320}, {0, 1000, -320}, {-1000, 1000, -320}, {.2f, .2f, .2f}, false);
        const float rise = -320 + 300 * std::tan(25 * 3.14159265f / 180);
        quad({0, -1000, -320}, {300, -1000, rise}, {300, 1000, rise}, {0, 1000, -320}, {.2f, .2f, .2f}, false);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
        auto crease = read();
        for (unsigned i = 0; i < w * h; ++i)
            assert(crease[i * 4] == 0x3266 && crease[i * 4 + 3] == 0x3800);
        std::cout << "Shallow terrain crease leaves ambient occlusion unchanged\n";
        // A low sun across the same crease: the rising face would shadow a band of the flat face beside the edge,
        // though the Gouraud-lit GS surface is smoothly lit there.
        const float elevation = 10 * 3.14159265f / 180;
        away.vector[0] = std::cos(elevation);
        away.vector[2] = std::sin(elevation);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
        auto lowSun = read();
        for (unsigned i = 0; i < w * h; ++i)
            assert(lowSun[i * 4] == 0x3266 && lowSun[i * 4 + 3] == 0x3800);
        std::cout << "Low sun over a shallow terrain crease casts no per-face band\n";
        // A native model does not shadow or occlude itself (a low-poly face would print its own facets), but
        // another model's identical geometry still shadows it.
        auto modelQuad = [](gsr::SceneModelMesh& mesh, float half, float z) {
            const float q[4][3] = {{-half, -half, z}, {half, -half, z}, {half, half, z}, {-half, half, z}};
            for (const auto& face : {std::array<unsigned, 3>{0, 1, 2}, std::array<unsigned, 3>{0, 2, 3}}) {
                gsr::SceneModelTriangle t;
                for (unsigned j = 0; j < 3; ++j)
                    std::copy(q[face[j]], q[face[j]] + 3, t.position[j]);
                mesh.triangles.push_back(t);
            }
        };
        away.vector[0] = 0;
        away.vector[2] = 1;
        auto receiver = std::make_shared<gsr::SceneModelMesh>(), blocker = std::make_shared<gsr::SceneModelMesh>(),
             both = std::make_shared<gsr::SceneModelMesh>();
        receiver->identity = 950;
        blocker->identity = 951;
        both->identity = 952;
        modelQuad(*receiver, 1000, -320);
        modelQuad(*blocker, 80, -250);
        modelQuad(*both, 1000, -320);
        modelQuad(*both, 80, -250);
        gsr::SceneModels actors = models;
        gsr::SceneModelInstance actor;
        actor.transform[0] = actor.transform[5] = actor.transform[10] = 1;
        actors.meshes = {both};
        actors.instances = {actor};
        triangles.clear();
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        auto selfShadow = read();
        for (unsigned i = 0; i < w * h; ++i)
            assert(selfShadow[i * 4] == 0x3266 && selfShadow[i * 4 + 3] == 0x3800);
        actors.meshes = {receiver, blocker};
        actors.instances = {actor, actor};
        actors.instances[1].mesh = 1;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        auto castShadow = read();
        unsigned cast = 0;
        for (unsigned i = 0; i < w * h; ++i)
            cast += castShadow[i * 4] < 0x3266;
        assert(castShadow[(32 * w + 32) * 4] < 0x3266 && cast > 25);
        std::cout << "Native model receives " << cast << " shadowed pixels from another model and none from itself\n";
        // A native-projected caster remains a receiver/reflector/AO contributor, but must not add a second direct
        // silhouette. Put the blocker beyond AO reach to isolate direct casting.
        actors.instances[1].transform[11] = 1000;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        assert(read()[(32 * w + 32) * 4] < 0x3266);
        actors.instances[1].nativeShadow = true;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        const auto nativeOwned = read();
        for (unsigned i = 0; i < w * h; ++i)
            assert(nativeOwned[i * 4] == 0x3266);
        actors.instances[1].nativeShadow = false;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        assert(read()[(32 * w + 32) * 4] < 0x3266);
        actors.instances[1].nativeShadow = true;
        actors.instances[1].transform[11] = 0;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &actors, shadows));
        assert(read()[(32 * w + 32) * 4] < 0x3266); // nearby native caster still contributes contact AO
        // A shadowed resident ridge (two faces 30 degrees apart) is lit per vertex by the GS. Its shadow must darken
        // smoothly across the ridge rather than in one flat-normal step per face.
        const float slope = std::tan(15 * 3.14159265f / 180), ridgeBack = -320 - 1000 * slope;
        quad({-1000, -1000, ridgeBack}, {0, -1000, -320}, {0, 1000, -320}, {-1000, 1000, ridgeBack}, {.2f, .2f, .2f},
             false);
        quad({0, -1000, -320}, {1000, -1000, ridgeBack}, {1000, 1000, ridgeBack}, {0, 1000, -320}, {.2f, .2f, .2f},
             false);
        std::vector<float> ridgeDepth(w * h);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x)
                ridgeDepth[y * w + x] = 32 * (1 - std::abs((x + .5f) / w * 2 - 1) * slope) / 320;
        context->UpdateSubresource(depth.Get(), 0, nullptr, ridgeDepth.data(), w * 4, 0);
        water.setStaticWorld(triangles, 10, 10);
        triangles.clear();
        // The sun is fully blocked beyond ambient-occlusion reach, so only the shading normal varies the ratio.
        const P sunward{.5f, 0, .8660254f}, across{-.8660254f, 0, .5f};
        const P blockerCentre{300, 0, 200};
        auto corner = [&](float a, float b) {
            return P{blockerCentre.x + across.x * a, blockerCentre.y + b, blockerCentre.z + across.z * a};
        };
        quad(corner(-3000, -3000), corner(3000, -3000), corner(3000, 3000), corner(-3000, 3000), {.5f, .5f, .5f},
             false);
        away.vector[0] = sunward.x;
        away.vector[1] = sunward.y;
        away.vector[2] = sunward.z;
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
        auto ridge = read();
        water.setStaticWorld({}, 0, 0);
        clear(depth.Get(), {.1f, 0, 0, 0});
        auto linear = [](uint16_t bits) {
            return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                              int((bits >> 10) & 31) - 25 + ((bits & 0x7c00) ? 0 : 1));
        };
        const unsigned row = 32 * w * 4;
        float largestStep = 0;
        for (unsigned x = 1; x < w; ++x)
            largestStep =
                (std::max)(largestStep, std::abs(linear(ridge[row + x * 4]) - linear(ridge[row + x * 4 - 4])));
        const float left = linear(ridge[row + 4]), right = linear(ridge[row + (w - 2) * 4]);
        assert(left < .2f && right < .2f && std::abs(left - right) > .003f);
        assert(largestStep < .25f * std::abs(left - right));
        std::cout << "Shadowed ridge darkens smoothly: largest step " << largestStep << " across a "
                  << std::abs(left - right) << " shading range\n";
        // Coarse terrain LOD draws the ground up to half a metre above or below the resident grid. At grazing views
        // that offset lies far outside the view-ray search, so the receiver must be found vertically instead.
        triangles.clear();
        quad({-6000, -300, 0}, {6000, -300, 0}, {6000, -300, -12000}, {-6000, -300, -12000}, {.2f, .2f, .2f}, false);
        quad({-6000, 400, 0}, {6000, 400, 0}, {6000, 400, -12000}, {-6000, 400, -12000}, {.5f, .5f, .5f}, false);
        away.vector[0] = away.vector[2] = 0;
        away.vector[1] = 1;
        for (const float drawn : {-150.f, -450.f}) {
            std::vector<float> groundDepth(w * h, 0);
            for (unsigned y = h / 2; y < h; ++y)
                for (unsigned x = 0; x < w; ++x)
                    groundDepth[y * w + x] = 32 * ((y + .5f) / h * 2 - 1) / -drawn;
            context->UpdateSubresource(depth.Get(), 0, nullptr, groundDepth.data(), w * 4, 0);
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, shadows));
            auto ground = read();
            unsigned shaded = 0;
            for (unsigned i = w * h / 2; i < w * h; ++i)
                shaded += ground[i * 4] < 0x3000;
            for (unsigned i = 0; i < w * h / 2; ++i)
                assert(ground[i * 4] == 0x3266);
            assert(shaded > w * h / 2 * 9 / 10);
            std::cout << "Ground drawn at " << drawn << " over resident terrain at -300 shades " << shaded
                      << " receiver pixels\n";
        }
        clear(depth.Get(), {.1f, 0, 0, 0});
    }
    // Canyon sky can be a tiny gap that all 15 legacy environment probes miss.
    // The reduction must observe it, retain weather offscreen, and clear it
    // when the native level changes rather than reflecting the water's color.
    c.cameraForward[1] = -.70710678f;
    c.cameraForward[2] = -.70710678f;
    c.cameraUp[1] = .70710678f;
    c.cameraUp[2] = -.70710678f;
    triangles.clear();
    quad({-800, -100, -40}, {800, -100, -40}, {800, -100, -800}, {-800, -100, -800}, {.2f, .3f, .4f}, true);
    clear(color.Get(), {.2f, .2f, .2f, .5f});
    clear(depth.Get(), {.001f, 0, 0, 0});
    models = {};
    models.level = 100;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto noSky = read();
    std::vector<uint16_t> skyColor(w * h * 4);
    std::vector<float> skyDepth(w * h, .001f);
    for (unsigned i = 0; i < w * h; ++i) {
        skyColor[i * 4] = skyColor[i * 4 + 1] = skyColor[i * 4 + 2] = 0x3266;
        skyColor[i * 4 + 3] = 0x3800;
    }
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 58; x < 60; ++x) {
            const auto i = y * w + x;
            skyColor[i * 4] = 0x3a00;
            skyColor[i * 4 + 1] = 0x3800;
            skyColor[i * 4 + 2] = 0x3400;
            skyDepth[i] = 0;
        }
    context->UpdateSubresource(color.Get(), 0, nullptr, skyColor.data(), w * 8, 0);
    context->UpdateSubresource(depth.Get(), 0, nullptr, skyDepth.data(), w * 4, 0);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto narrowSky = read();
    unsigned skyReflections = 0;
    for (unsigned i = 30 * w; i < w * h; ++i) {
        skyReflections += narrowSky[i * 4] != noSky[i * 4];
        assert(narrowSky[i * 4 + 3] == 0x3800);
    }
    assert(skyReflections > 25);
    clear(color.Get(), {.2f, .2f, .2f, .5f});
    clear(depth.Get(), {.001f, 0, 0, 0});
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto retainedSky = read();
    for (unsigned i = 30 * w; i < w * h; ++i)
        for (unsigned j = 0; j < 4; ++j)
            assert(retainedSky[i * 4 + j] == narrowSky[i * 4 + j]);
    models.level = 101;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == noSky);
    std::cout << "Narrow native sky gap affected " << skyReflections
              << " reflection pixels; offscreen weather retention and level reset passed\n";
    // Learn two differently coloured sky directions, then hide all sky pixels.
    // Offscreen water misses must retain direction, not collapse to one tint.
    models.level = 103;
    for (unsigned i = 0; i < w * h; ++i) {
        const bool sky = i / w < 24, left = i % w < w / 2;
        skyDepth[i] = sky ? 0 : .001f;
        skyColor[i * 4] = sky ? (left ? 0x3c00 : 0) : 0x3266;
        skyColor[i * 4 + 1] = sky ? 0 : 0x3266;
        skyColor[i * 4 + 2] = sky ? (left ? 0 : 0x3c00) : 0x3266;
    }
    context->UpdateSubresource(color.Get(), 0, nullptr, skyColor.data(), w * 8, 0);
    context->UpdateSubresource(depth.Get(), 0, nullptr, skyDepth.data(), w * 4, 0);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    clear(color.Get(), {.2f, .2f, .2f, .5f});
    clear(depth.Get(), {.001f, 0, 0, 0});
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto directionalSky = read();
    const unsigned left = (35 * w + 20) * 4, right = (35 * w + 43) * 4;
    assert(directionalSky[left] > directionalSky[left + 2]);
    assert(directionalSky[right + 2] > directionalSky[right]);
    c.cameraRight[0] = -1;
    c.cameraForward[2] *= -1;
    c.cameraUp[2] *= -1;
    for (auto& t : triangles)
        for (auto& p : t.p) {
            p.x = -p.x;
            p.z = -p.z;
        }
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto turnedSky = read();
    assert(turnedSky[left + 2] > turnedSky[left] && turnedSky[right] > turnedSky[right + 2]);
    c.cameraRight[0] = 1;
    c.cameraForward[2] *= -1;
    c.cameraUp[2] *= -1;
    for (auto& t : triangles)
        for (auto& p : t.p) {
            p.x = -p.x;
            p.z = -p.z;
        }
    models.level = 104;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == noSky);
    std::cout << "Offscreen sky retains distinct world directions and clears all lobes on level change\n";
    // Sky can be confined to the lower viewport by pitching the camera or
    // looking through an opening. It must still seed retained radiance.
    models.level = 105;
    for (unsigned i = 0; i < w * h; ++i) {
        skyDepth[i] = .001f;
        for (unsigned j = 0; j < 3; ++j)
            skyColor[i * 4 + j] = 0x3266;
    }
    for (unsigned y = 56; y < 58; ++y)
        for (unsigned x = 58; x < 60; ++x) {
            unsigned i = y * w + x;
            skyDepth[i] = 0;
            for (unsigned j = 0; j < 3; ++j)
                skyColor[i * 4 + j] = 0x3c00;
        }
    context->UpdateSubresource(color.Get(), 0, nullptr, skyColor.data(), w * 8, 0);
    context->UpdateSubresource(depth.Get(), 0, nullptr, skyDepth.data(), w * 4, 0);
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    clear(color.Get(), {.2f, .2f, .2f, .5f});
    clear(depth.Get(), {.001f, 0, 0, 0});
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    auto lowerSky = read();
    assert(lowerSky[left] > noSky[left]);
    models.level = 106;
    assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, true, {}, &models));
    assert(read() == noSky);
    std::cout << "Lower-viewport sky observation, offscreen retention and reset passed\n";
    // Crossing the screen-radiance depth tolerance must fade to the exported
    // material, not abruptly exchange a bright screen sample for a dark prop.
    c.cameraForward[1] = 0;
    c.cameraForward[2] = -1;
    c.cameraUp[1] = 1;
    c.cameraUp[2] = 0;
    triangles.clear();
    models = {};
    models.level = 102;
    quad({-400, -100, -200}, {400, -100, -200}, {400, 500, -200}, {-400, 500, -200}, {.1f, .1f, .1f}, false);
    quad({-300, -20, -30}, {300, -20, -30}, {300, -20, -300}, {-300, -20, -300}, {.2f, .3f, .4f}, true);
    for (unsigned i = 0; i < w * h; ++i) {
        skyColor[i * 4] = skyColor[i * 4 + 1] = skyColor[i * 4 + 2] = i / w < 32 ? 0x3c00 : 0x3266;
        skyColor[i * 4 + 3] = 0x3800;
    }
    context->UpdateSubresource(color.Get(), 0, nullptr, skyColor.data(), w * 8, 0);
    float reflectionTime = 1;
    auto sampleDepth = [&](float d) {
        for (unsigned i = 0; i < w * h; ++i)
            skyDepth[i] = i / w < 32 ? d : .001f;
        context->UpdateSubresource(depth.Get(), 0, nullptr, skyDepth.data(), w * 4, 0);
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, reflectionTime, true, {}, &models));
        return read();
    };
    auto matched = sampleDepth(.16f), edgeInside = sampleDepth(.16160f), edgeOutside = sampleDepth(.16164f);
    auto half = [](uint16_t bits) {
        return std::ldexp(float((bits & 1023) + ((bits & 0x7c00) ? 1024 : 0)),
                          int((bits >> 10) & 31) - 25 + ((bits & 0x7c00) ? 0 : 1));
    };
    float largestJump = 0, screenContribution = 0;
    for (unsigned i = 48 * w; i < w * h; ++i) {
        largestJump = (std::max)(largestJump, std::abs(half(edgeInside[i * 4]) - half(edgeOutside[i * 4])));
        screenContribution = (std::max)(screenContribution, std::abs(half(matched[i * 4]) - half(edgeOutside[i * 4])));
        assert(edgeInside[i * 4 + 3] == 0x3800 && edgeOutside[i * 4 + 3] == 0x3800);
    }
    std::cout << "Reflection depth transition maximum jump=" << largestJump
              << "; valid screen contribution=" << screenContribution << '\n';
    assert(screenContribution > .01f && largestJump < .01f);
    // High-contrast reflected detail must change smoothly
    // through wave motion. Nearest screen sampling produces jumps
    // even though the ray continues to hit the same physical surface.
    // Steps are 1 ms: the waves move at deep-water dispersion speeds.
    for (unsigned i = 0; i < w * h; ++i)
        for (unsigned j = 0; j < 3; ++j)
            skyColor[i * 4 + j] = i / w < 32 ? ((i % w) & 1 ? 0x3c00 : 0) : 0x3266;
    context->UpdateSubresource(color.Get(), 0, nullptr, skyColor.data(), w * 8, 0);
    auto previous = sampleDepth(.16f);
    float motionJump = 0;
    for (unsigned step = 1; step <= 100; ++step) {
        reflectionTime = 1 + float(step) * .001f;
        auto current = sampleDepth(.16f);
        for (unsigned y = 48; y < h; ++y)
            for (unsigned x = 8; x < w - 8; ++x) {
                unsigned i = (y * w + x) * 4;
                motionJump = (std::max)(motionJump, std::abs(half(current[i]) - half(previous[i])));
                assert(current[i + 3] == 0x3800);
            }
        previous = std::move(current);
    }
    c.jitterPixels[0] = 0;
    std::cout << "Subpixel reflected detail maximum jump=" << motionJump << '\n';
    assert(motionJump < .02f);
    // Opaque transport uses offscreen scene geometry, independently of water, DLSS and the shadow switch.
    // A red wall behind the camera returns real coloured radiance; a black blocker removes that transport.
    {
        c = {};
        c.currentViewToClip[0] = c.currentViewToClip[5] = 1;
        c.currentViewToClip[11] = -1;
        c.currentViewToClip[14] = 32;
        c.clipToCameraView[0] = c.clipToCameraView[5] = 1;
        c.clipToCameraView[11] = 1.f / 32;
        c.clipToCameraView[14] = -1;
        c.cameraRight[0] = c.cameraUp[1] = 1;
        c.cameraForward[2] = -1;
        c.nearPlane = 32;
        clear(color.Get(), {.2f, .2f, .2f, .5f});
        clear(depth.Get(), {.1f, 0, 0, 0});
        models = {};
        for (auto& channel : models.lighting.ambient)
            channel = 1;
        triangles.clear();
        quad({-1000, -1000, -320}, {1000, -1000, -320}, {1000, 1000, -320}, {-1000, 1000, -320}, {.5f, .5f, .5f},
             false);
        quad({-10000, -10000, 400}, {10000, -10000, 400}, {10000, 10000, 400}, {-10000, 10000, 400}, {1, 0, 0}, false);
        gsr::surface::RayFog fog;
        auto transport = [&](bool gi, bool reflections) {
            gsr::surface::RayOptions options{false, false};
            options.fog = fog;
            options.globalIllumination = gi;
            options.materialReflections = reflections;
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, options));
            return read();
        };
        auto energy = [&](const std::vector<uint16_t>& image, unsigned channel) {
            float sum = 0;
            for (unsigned y = 24; y < 40; ++y)
                for (unsigned x = 24; x < 40; ++x) {
                    const unsigned i = (y * w + x) * 4;
                    for (unsigned rgb = 0; rgb < 3; ++rgb)
                        assert((image[i + rgb] & 0x7c00) != 0x7c00);
                    assert(image[i + 3] == 0x3800);
                    sum += half(image[i + channel]);
                }
            return sum / 256;
        };
        const auto bounced = transport(true, false);
        assert(energy(bounced, 0) > .3f && std::abs(energy(bounced, 1) - .2f) < .001f);
        // Bounced light fades with the surface in the raster's distance fog, as shadows do (issue #8).
        fog = {{.3f, .3f, .3f}, 400, .01f};
        assert(transport(true, false) == bounced);
        fog = {{.3f, .3f, .3f}, 220, .005f};
        const float hazy = energy(transport(true, false), 0);
        assert(hazy > .2f + .01f && hazy < energy(bounced, 0) - .01f);
        fog = {{.3f, .3f, .3f}, 100, .01f};
        const float hidden = energy(transport(true, false), 0);
        assert(std::abs(hidden - .2f) < .001f);
        fog = {};
        std::cout << "Bounced light in fog: before it " << energy(bounced, 0) << ", half " << hazy << ", full "
                  << hidden << "\n";
        // Half-resolution denoising must stop at a depth edge. The right half's raster depth has no matching
        // resident surface, so neither a neighbouring red GI sample nor a terrain fallback may colour it.
        std::vector<float> edgeDepth(w * h, .1f);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = w / 2; x < w; ++x)
                edgeDepth[y * w + x] = .05f;
        context->UpdateSubresource(depth.Get(), 0, nullptr, edgeDepth.data(), w * 4, 0);
        const auto edge = transport(true, false);
        for (unsigned y = 24; y < 40; ++y) {
            assert(half(edge[(y * w + w / 2 - 1) * 4]) > .3f);
            assert(edge[(y * w + w / 2) * 4] == 0x3266);
            assert(edge[(y * w + w / 2) * 4 + 3] == 0x3800);
        }
        clear(depth.Get(), {.1f, 0, 0, 0});
        quad({-10000, -10000, 100}, {10000, -10000, 100}, {10000, 10000, 100}, {-10000, 10000, 100}, {0, 0, 0}, false);
        const auto blocked = transport(true, false);
        assert(energy(blocked, 0) < energy(bounced, 0) - .05f);
        triangles.resize(4);
        for (unsigned t = 0; t < 2; ++t) {
            triangles[t].roughness = .04f;
            triangles[t].reflectance = .8f;
        }
        const auto polished = transport(false, true);
        assert(energy(polished, 0) > .5f && energy(polished, 1) < .15f);
        for (unsigned t = 0; t < 2; ++t)
            triangles[t].reflectance = .04f;
        const auto dielectric = transport(false, true);
        assert(energy(dielectric, 0) < energy(polished, 0) - .1f);
        for (unsigned t = 0; t < 2; ++t) {
            triangles[t].reflectance = .8f;
            triangles[t].roughness = .95f;
        }
        const auto rough = transport(false, true);
        assert(energy(rough, 0) < energy(polished, 0) - .05f);
        // Native diffuse textures (default rough dielectric) keep their colour: a rough sky lobe added on top of
        // their baked lighting washed the ground out (GitHub issue 1). Only glossy materials reflect.
        assert(!gsr::surface::rayMaterialGlossy(.75f) && gsr::surface::rayMaterialGlossy(.5f));
        for (unsigned t = 0; t < 2; ++t) {
            triangles[t].roughness = .75f;
            triangles[t].reflectance = .04f;
        }
        const auto nativeRough = transport(false, true);
        for (unsigned channel = 0; channel < 3; ++channel)
            assert(std::abs(energy(nativeRough, channel) - .2f) < .001f);
        for (unsigned t = 0; t < 2; ++t) {
            triangles[t].roughness = .95f;
            triangles[t].reflectance = .8f;
        }
        // Constant-radiance furnace: every valid reflected sample sees the same .2 display radiance as the
        // receiver. Reflected energy must replace exactly the diffuse energy removed, at every roughness.
        // A smooth-view Fresnel attenuation paired with rough GGX additions fails this balance badly at high F0.
        // This plane covers the complete sampled +Z hemisphere, including near-tangent rough rays.
        for (unsigned t = 2; t < 4; ++t) {
            for (float& channel : triangles[t].color)
                channel = .2f;
            for (auto& p : triangles[t].p) {
                p.x = std::copysign(1e7f, p.x);
                p.y = std::copysign(1e7f, p.y);
            }
        }
        for (const float roughness : {.04f, .5f, .95f}) {
            for (unsigned t = 0; t < 2; ++t)
                triangles[t].roughness = roughness;
            const auto furnace = transport(false, true);
            for (unsigned y = 24; y < 40; ++y)
                for (unsigned x = 24; x < 40; ++x) {
                    const unsigned i = (y * w + x) * 4;
                    for (unsigned channel = 0; channel < 3; ++channel)
                        assert(std::abs(half(furnace[i + channel]) - .2f) < .001f);
                    assert(furnace[i + 3] == 0x3800);
                }
        }
        std::cout << "Constant-radiance GGX furnace preserves diffuse/specular energy across roughness\n";
        for (unsigned t = 0; t < 2; ++t)
            triangles[t].roughness = .5f; // the roughest material that still reflects
        // A black reflection removes scalar energy from each pixel's own texture. Half-resolution filtering must
        // not transfer the sampled neighbour's coloured RGB subtraction onto a differently coloured local texel.
        for (unsigned t = 2; t < 4; ++t)
            for (float& channel : triangles[t].color)
                channel = 0;
        std::vector<uint16_t> checker(w * h * 4);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const unsigned i = (y * w + x) * 4;
                checker[i] = ((x + y) & 1) ? 0x3666 : 0x3266;
                checker[i + 1] = ((x + y) & 1) ? 0x3266 : 0x3666;
                checker[i + 2] = 0x2e66;
                checker[i + 3] = 0x3800;
            }
        context->UpdateSubresource(color.Get(), 0, nullptr, checker.data(), w * 8, 0);
        const auto localEnergy = transport(false, true);
        for (unsigned y = 24; y < 40; ++y)
            for (unsigned x = 24; x < 40; ++x) {
                const unsigned i = (y * w + x) * 4;
                const float r = half(localEnergy[i]), g = half(localEnergy[i + 1]), b = half(localEnergy[i + 2]);
                assert(r > .01f);
                assert(std::abs(g / r - (((x + y) & 1) ? .5f : 2.f)) < .01f);
                assert(std::abs(b / r - (((x + y) & 1) ? .25f : .5f)) < .01f);
                assert(localEnergy[i + 3] == 0x3800);
            }
        clear(color.Get(), {.2f, .2f, .2f, .5f});
        std::cout << "Filtered reflection energy preserves each local coloured texel's channel ratios\n";
        for (unsigned t = 0; t < 2; ++t)
            triangles[t].transparent = true;
        const auto foliage = transport(false, true);
        assert(std::abs(energy(foliage, 0) - .2f) < .001f);
        const gsr::surface::RayOptions onlyShadows{false, true};
        assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, onlyShadows));
        const auto disabled = read();
        for (unsigned i = 0; i < w * h; ++i)
            assert(disabled[i * 4] == 0x3266 && disabled[i * 4 + 1] == 0x3266 && disabled[i * 4 + 2] == 0x3266 &&
                   disabled[i * 4 + 3] == 0x3800);
        std::cout << "Offscreen coloured diffuse bounce, blocker suppression, opaque roughness/F0, foliage "
                     "exclusion and disabled preservation passed\n";
        // A visible red wall shares a valid raster depth with a green camera overlay. The overlay is not outgoing
        // surface radiance and must never become green indirect illumination on the receiver below it.
        triangles.clear();
        quad({-1000, -1000, -320}, {1000, -1000, -320}, {1000, 1000, -320}, {-1000, 1000, -320}, {.5f, .5f, .5f},
             false);
        quad({80, -1000, -320}, {80, -1000, -80}, {80, 1000, -80}, {80, 1000, -320}, {1, 0, 0}, false);
        std::vector<float> wallDepth(w * h, .1f);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 40; x < w; ++x)
                wallDepth[y * w + x] = .4f * ((x + .5f) / w * 2 - 1);
        context->UpdateSubresource(depth.Get(), 0, nullptr, wallDepth.data(), w * 4, 0);
        const auto withoutOverlay = transport(true, false);
        std::vector<uint16_t> overlay(w * h * 4, 0x3266);
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const unsigned i = (y * w + x) * 4;
                overlay[i + 3] = 0x3800;
                if (x >= 40) {
                    overlay[i] = overlay[i + 2] = 0;
                    overlay[i + 1] = 0x3c00;
                }
            }
        context->UpdateSubresource(color.Get(), 0, nullptr, overlay.data(), w * 8, 0);
        const auto withOverlay = transport(true, false);
        assert(energy(withoutOverlay, 0) > energy(withoutOverlay, 1) + .01f);
        for (unsigned y = 24; y < 40; ++y)
            for (unsigned x = 24; x < 40; ++x)
                for (unsigned channel = 0; channel < 4; ++channel) {
                    const unsigned i = (y * w + x) * 4 + channel;
                    assert(withOverlay[i] == withoutOverlay[i]);
                }
        std::cout << "Depth-valid camera overlays cannot contaminate coloured secondary transport\n";
    }
    // Sparse material changes in separated upload blocks must reach the GPU. Padding is behind the receiver,
    // outside the bounded diffuse transport rays; adding/removing it changes buffer layout without changing light.
    {
        clear(color.Get(), {.2f, .2f, .2f, .5f});
        clear(depth.Get(), {.1f, 0, 0, 0});
        models = {};
        for (auto& channel : models.lighting.ambient)
            channel = 1;
        triangles.clear();
        quad({-1000, -1000, -320}, {1000, -1000, -320}, {1000, 1000, -320}, {-1000, 1000, -320}, {.5f, .5f, .5f},
             false);
        gsr::surface::Triangle padding{{{100000, 0, -100000}, {100001, 0, -100000}, {100000, 1, -100000}},
                                       {.2f, .2f, .2f}};
        triangles.resize(128, padding);
        quad({-10000, -10000, 400}, {0, -10000, 400}, {0, 10000, 400}, {-10000, 10000, 400}, {1, 0, 0}, false);
        triangles.resize(384, padding);
        quad({0, -10000, 400}, {10000, -10000, 400}, {10000, 10000, 400}, {0, 10000, 400}, {0, 0, 1}, false);
        triangles.resize(514, padding);
        gsr::surface::RayOptions gi{false, false};
        gi.globalIllumination = true;
        auto renderBlocks = [&] {
            assert(water.render(color.Get(), depth.Get(), output.Get(), c, triangles, 1, false, {}, &models, gi));
            return read();
        };
        const auto original = renderBlocks();
        assert(renderBlocks() == original); // exact recapture: all dynamic blocks may be skipped
        for (unsigned t : {128u, 129u}) {
            triangles[t].color[0] = 0;
            triangles[t].color[1] = 1;
        }
        const auto firstChanged = renderBlocks();
        assert(firstChanged != original);
        for (unsigned t : {384u, 385u}) {
            triangles[t].color[0] = 1;
            triangles[t].color[2] = 0;
        }
        const auto separatedChanges = renderBlocks();
        assert(separatedChanges != firstChanged);
        assert(renderBlocks() == separatedChanges);
        for (unsigned t : {128u, 129u}) {
            triangles[t].color[0] = 1;
            triangles[t].color[1] = 0;
        }
        for (unsigned t : {384u, 385u}) {
            triangles[t].color[0] = 0;
            triangles[t].color[2] = 1;
        }
        assert(renderBlocks() == original); // two separated dirty ranges in a single submission
        triangles.resize(386);
        assert(renderBlocks() == original); // shrinking invalidates the retained byte extent
        triangles.resize(642, padding);
        assert(renderBlocks() == original); // growing cannot reuse bytes left by a larger earlier submission
        const std::array staticPadding{padding, padding};
        water.setStaticWorld(staticPadding, 1001, 1001);
        assert(renderBlocks() == original); // static triangle prefix changes the dynamic GPU destination offset
        water.setStaticWorld({}, 1002, 1002);
        assert(renderBlocks() == original);
        std::cout << "Sparse dynamic upload changes, recaptures, shrink/grow and static-prefix rebasing passed\n";
    }
}
