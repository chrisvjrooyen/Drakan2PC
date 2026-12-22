// FSR upscaling on a synthetic moving picture with a known answer: which signs of jitter and motion the runtime
// expects, what a reset does, and that a failed or unshared input is handled. Needs AMD's DLLs (DRAKAN_FSR_DIR) and a
// Direct3D 12 GPU, else it skips (77).
//   gsr_test_fsr_upscaler                      the checks
//   gsr_test_fsr_upscaler time w h W H [n]     GPU and CPU cost at real sizes, FSR (and DLSS where it runs)
//   gsr_test_fsr_upscaler dump <folder>        the last picture of each run as PPM
//   gsr_test_fsr_upscaler step close|switch|lost-after|lost-before|lost-pipeline|lost-during [us]
//                                              one life-cycle check alone, for a debugger
//   gsr_test_fsr_upscaler replay <in> <W> <H> <out> [first]
//       the upscalers on recorded game frames (GSR_TEMPORAL_DUMP_DIR and _EPOCHS, plus that run's DRAKAN_DLSS_LOG
//       output as <in>/log.txt): the same inputs for each one, pictures from frame `first` on as PPM
#include "fsr_upscaler.h"
#include "sr_combined.h"

#include <DirectXPackedVector.h>
#include <d3d12.h>
#include <dxgi.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

namespace {
struct Failed : std::runtime_error { // a check of this test, not something that AMD's runtime threw
    using std::runtime_error::runtime_error;
};
void require(bool ok, const char* what) {
    if (!ok)
        throw Failed(what);
}

struct Vec2 {
    float x = 0, y = 0;
};
struct Picture {
    uint32_t w = 0, h = 0;
    std::vector<float> rgb;
};

// The picture in output pixels: a back layer of thin lines and small dots that pans, and a disc in front of it that
// moves the other way. Depth is reversed (near = large).
struct Scene {
    Vec2 pan, disc; // velocity in output pixels per frame
    float w = 0, h = 0;

    static float lines(float x, float y) {
        const float a = std::fabs(std::fmod(std::fabs(x * 0.94f + y * 0.34f), 17.0f) - 8.5f) < 0.8f ? 0.75f : 0.0f;
        const float b = std::fabs(std::fmod(std::fabs(y * 0.97f - x * 0.24f), 23.0f) - 11.5f) < 0.6f ? 0.55f : 0.0f;
        return std::max(a, b);
    }
    bool onDisc(Vec2 p, float t) const {
        const float cx = w * 0.4f + disc.x * t, cy = h * 0.5f + disc.y * t;
        return (p.x - cx) * (p.x - cx) + (p.y - cy) * (p.y - cy) < h * h * 0.04f;
    }
    void color(Vec2 p, float t, float* out) const {
        if (onDisc(p, t)) {
            const float x = p.x - disc.x * t, y = p.y - disc.y * t;
            const float check =
                (static_cast<int>(std::floor(x / 9)) + static_cast<int>(std::floor(y / 9))) & 1 ? 0.7f : 0.3f;
            out[0] = check;
            out[1] = check * 0.6f;
            out[2] = 0.2f;
            return;
        }
        const float x = p.x - pan.x * t + 4000, y = p.y - pan.y * t + 4000;
        const float l = lines(x, y);
        out[0] = 0.12f + l;
        out[1] = 0.2f + l * 0.9f;
        out[2] = 0.25f + 0.1f * std::sin(x * 0.02f) + l * 0.5f;
    }
};

struct Gpu {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;

    ComPtr<ID3D11Texture2D> texture(uint32_t w, uint32_t h, DXGI_FORMAT format, bool shared) const {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        d.MiscFlags = shared ? D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE : 0;
        ComPtr<ID3D11Texture2D> t;
        require(SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &t)), "test texture");
        return t;
    }
    Picture read(ID3D11Texture2D* source) const {
        D3D11_TEXTURE2D_DESC d{};
        source->GetDesc(&d);
        d.BindFlags = 0;
        d.MiscFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        require(SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &staging)), "staging texture");
        ctx->CopyResource(staging.Get(), source);
        D3D11_MAPPED_SUBRESOURCE m{};
        require(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)), "map");
        Picture p{d.Width, d.Height, {}};
        p.rgb.resize(size_t{d.Width} * d.Height * 3);
        for (uint32_t y = 0; y < d.Height; ++y) {
            const auto* row =
                reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t{m.RowPitch} * y);
            for (uint32_t x = 0; x < d.Width; ++x)
                for (int c = 0; c < 3; ++c)
                    p.rgb[(size_t{y} * d.Width + x) * 3 + c] =
                        DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + c]);
        }
        ctx->Unmap(staging.Get(), 0);
        return p;
    }
};

float halton(uint32_t n, uint32_t base) {
    float r = 0, f = 1;
    for (; n; n /= base) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(n % base);
    }
    return r;
}

Picture truth(const Scene& scene, uint32_t W, uint32_t H, float t) {
    constexpr int kGrid = 6;
    Picture p{W, H, std::vector<float>(size_t{W} * H * 3)};
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            for (int s = 0; s < kGrid * kGrid; ++s) {
                float c[3];
                scene.color({static_cast<float>(x) + (static_cast<float>(s % kGrid) + .5f) / kGrid,
                             static_cast<float>(y) + (static_cast<float>(s / kGrid) + .5f) / kGrid},
                            t, c);
                for (int k = 0; k < 3; ++k)
                    p.rgb[(size_t{y} * W + x) * 3 + k] += c[k] / (kGrid * kGrid);
            }
    return p;
}

double psnr(const Picture& a, const Picture& b) {
    double sum = 0;
    size_t n = 0;
    const uint32_t edge = 24; // new content enters at the border
    for (uint32_t y = edge; y < a.h - edge; ++y)
        for (uint32_t x = edge; x < a.w - edge; ++x)
            for (int c = 0; c < 3; ++c, ++n) {
                const double d =
                    std::clamp(a.rgb[(size_t{y} * a.w + x) * 3 + c], 0.0f, 1.0f) - b.rgb[(size_t{y} * a.w + x) * 3 + c];
                sum += d * d;
            }
    return 10 * std::log10(static_cast<double>(n) / std::max(sum, 1e-12));
}

void writePpm(const std::string& path, const Picture& p) {
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fprintf(f, "P6 %u %u 255\n", p.w, p.h);
        for (float v : p.rgb)
            std::fputc(static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)), f);
        std::fclose(f);
    }
}

struct Signs {
    float jitter = 1, motion = 1;
};

struct Run {
    Gpu& gpu;
    Scene scene;
    uint32_t w, h, W, H;
    bool shared = true;

    Picture play(gsr::Upscaler& up, uint32_t first, uint32_t frames, Signs signs = {}, int resetAt = -1) const {
        auto color = gpu.texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, shared);
        auto depth = gpu.texture(w, h, DXGI_FORMAT_R32_FLOAT, shared);
        auto motion = gpu.texture(w, h, DXGI_FORMAT_R16G16_FLOAT, shared);
        auto out = gpu.texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, shared);
        std::vector<uint16_t> rgba(size_t{w} * h * 4), mv(size_t{w} * h * 2);
        std::vector<float> z(size_t{w} * h);
        const float ratio = static_cast<float>(W) / static_cast<float>(w);
        using DirectX::PackedVector::XMConvertFloatToHalf;
        for (uint32_t i = 0; i < frames; ++i) {
            const float t = static_cast<float>(first + i);
            const Vec2 j{halton(i % 32 + 1, 2) - .5f, halton(i % 32 + 1, 3) - .5f};
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const size_t k = size_t{y} * w + x;
                    // The geometry moved by +j, so this pixel's centre shows what lies at centre - j.
                    const Vec2 p{(static_cast<float>(x) + .5f - j.x) * ratio,
                                 (static_cast<float>(y) + .5f - j.y) * ratio};
                    float c[3];
                    scene.color(p, t, c);
                    for (int n = 0; n < 3; ++n)
                        rgba[k * 4 + n] = XMConvertFloatToHalf(c[n]);
                    rgba[k * 4 + 3] = XMConvertFloatToHalf(1);
                    const bool front = scene.onDisc(p, t);
                    const Vec2 v = front ? scene.disc : scene.pan;
                    mv[k * 2] = XMConvertFloatToHalf(-v.x / ratio);
                    mv[k * 2 + 1] = XMConvertFloatToHalf(-v.y / ratio);
                    z[k] = 32.0f / (front ? 800.0f : 4000.0f);
                }
            gpu.ctx->UpdateSubresource(color.Get(), 0, nullptr, rgba.data(), w * 8, 0);
            gpu.ctx->UpdateSubresource(motion.Get(), 0, nullptr, mv.data(), w * 4, 0);
            gpu.ctx->UpdateSubresource(depth.Get(), 0, nullptr, z.data(), w * 4, 0);
            gsr::Upscaler::Inputs in;
            in.color = color.Get();
            in.depth = depth.Get();
            in.mv = motion.Get();
            in.out = out.Get();
            in.jitterX = j.x * signs.jitter;
            in.jitterY = j.y * signs.jitter;
            in.mvScaleX = in.mvScaleY = signs.motion;
            in.reset = i == 0 || static_cast<int>(i) == resetAt;
            in.cameraNear = 32;
            in.cameraFovY = 0.87f;
            require(up.evaluate(in), "evaluate");
        }
        return gpu.read(out.Get());
    }
};

gsr::Upscaler::Desc describe(uint32_t w, uint32_t h, uint32_t W, uint32_t H) {
    gsr::Upscaler::Desc d;
    d.renderW = w;
    d.renderH = h;
    d.outW = W;
    d.outH = H;
    d.mode = 2;
    return d;
}

int timeRun(Gpu& gpu, uint32_t w, uint32_t h, uint32_t W, uint32_t H, uint32_t frames) {
    auto color = gpu.texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    auto depth = gpu.texture(w, h, DXGI_FORMAT_R32_FLOAT, true);
    auto motion = gpu.texture(w, h, DXGI_FORMAT_R16G16_FLOAT, true);
    auto out = gpu.texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    auto measure = [&](const char* label, gsr::Upscaler& up) {
        struct Timer {
            ComPtr<ID3D11Query> disjoint, begin, end;
        };
        std::vector<Timer> timers(4);
        for (Timer& t : timers) {
            D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            gpu.dev->CreateQuery(&q, &t.disjoint);
            q.Query = D3D11_QUERY_TIMESTAMP;
            gpu.dev->CreateQuery(&q, &t.begin);
            gpu.dev->CreateQuery(&q, &t.end);
        }
        std::vector<double> gpuMs, cpuUs;
        for (uint32_t i = 0; i < frames; ++i) {
            Timer& t = timers[i % timers.size()];
            if (i >= timers.size()) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
                UINT64 a = 0, b = 0;
                while (gpu.ctx->GetData(t.disjoint.Get(), &dj, sizeof dj, 0) == S_FALSE)
                    Sleep(0);
                while (gpu.ctx->GetData(t.begin.Get(), &a, sizeof a, 0) == S_FALSE)
                    Sleep(0);
                while (gpu.ctx->GetData(t.end.Get(), &b, sizeof b, 0) == S_FALSE)
                    Sleep(0);
                if (!dj.Disjoint && b > a && i > 60)
                    gpuMs.push_back(1000.0 * static_cast<double>(b - a) / static_cast<double>(dj.Frequency));
            }
            gpu.ctx->Begin(t.disjoint.Get());
            gpu.ctx->End(t.begin.Get());
            gsr::Upscaler::Inputs in;
            in.color = color.Get();
            in.depth = depth.Get();
            in.mv = motion.Get();
            in.out = out.Get();
            in.jitterX = halton(i % 32 + 1, 2) - .5f;
            in.jitterY = halton(i % 32 + 1, 3) - .5f;
            in.reset = i == 0;
            const auto start = Clock::now();
            require(up.evaluate(in), "evaluate");
            if (i > 60)
                cpuUs.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
            gpu.ctx->End(t.end.Get());
            gpu.ctx->End(t.disjoint.Get());
            gpu.ctx->Flush();
            for (const auto next = start + std::chrono::milliseconds(4); Clock::now() < next;)
                std::this_thread::yield(); // about 250 fps: the GPU idles between frames, as in the game
        }
        auto at = [](std::vector<double>& v, double q) {
            std::sort(v.begin(), v.end());
            return v.empty() ? 0.0 : v[static_cast<size_t>(q * static_cast<double>(v.size() - 1))];
        };
        std::printf("%-22s %ux%u -> %ux%u: D3D11 timeline %.3f ms (p10 %.3f, p90 %.3f), evaluate call %.0f us (p10 "
                    "%.0f, p90 %.0f)\n",
                    label, w, h, W, H, at(gpuMs, .5), at(gpuMs, .1), at(gpuMs, .9), at(cpuUs, .5), at(cpuUs, .1),
                    at(cpuUs, .9));
    };
    std::string status;
    for (int round = 0; round < 2; ++round) {
        for (const bool compute : {false, true}) {
            gsr::FsrOptions options = gsr::fsrOptions();
            options.computeQueue = compute;
            const auto start = Clock::now();
            auto up = gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status, options);
            require(up != nullptr, status.c_str());
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (!round)
                std::printf("%s, created in %.0f ms\n", up->name().c_str(), ms);
            measure(compute ? "FSR, compute queue" : "FSR, direct queue", *up);
        }
        if (auto dlss = gsr::createDlssUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status))
            measure("DLSS", *dlss);
        else
            std::printf("DLSS: %s\n", status.c_str());
    }
    gsr::dlssShutdown(gpu.dev.Get()); // NGX does not survive the end of the process without it
    return 0;
}

// An empty picture of the renderer's formats.
struct BlankInputs {
    ComPtr<ID3D11Texture2D> color, depth, motion, out;
    gsr::Upscaler::Inputs in;
    BlankInputs(Gpu& gpu, uint32_t w, uint32_t h, uint32_t W, uint32_t H)
        : color(gpu.texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true)),
          depth(gpu.texture(w, h, DXGI_FORMAT_R32_FLOAT, true)),
          motion(gpu.texture(w, h, DXGI_FORMAT_R16G16_FLOAT, true)),
          out(gpu.texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) {
        in.color = color.Get();
        in.depth = depth.Get();
        in.mv = motion.Get();
        in.out = out.Get();
    }
};

// The renderer drops an upscaler when the player picks another one, another size or leaves the game: here right after
// an evaluation, before the GPU has begun with it.
void switchWhileBusy(Gpu& gpu) {
    std::string status;
    const uint32_t sizes[][4] = {{480, 270, 720, 405}, {1024, 1024, 1536, 1536}, {853, 853, 1280, 1280}};
    for (int round = 0; round < 12; ++round) {
        const auto& [w, h, W, H] = sizes[round % 3];
        const bool dlss = round % 4 == 3;
        auto up = dlss ? gsr::createDlssUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status)
                       : gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status);
        if (dlss && !up)
            continue; // no NVIDIA GPU or no nvngx_dlss.dll here
        require(up != nullptr, status.c_str());
        BlankInputs blank(gpu, w, h, W, H);
        for (int i = 0; i <= round % 5; ++i)
            require(up->evaluate(blank.in), "evaluate an empty picture");
        up.reset();
        gpu.read(blank.out.Get()); // Direct3D 11 must not wait for a signal that never comes
    }
    std::printf("switched 12 times with work in flight\n");
}

// The Direct3D 12 device goes away (driver update, GPU reset). FSR has to say so and stop: no exception, which would
// end the game, and no hang. False: the lost device is still held, so this process can not start FSR again (AMD's
// runtime does not always let go of it when the loss came in the middle of a call).
enum class Loss { BeforeTheFirst, AfterOne, During };
ComPtr<ID3D12Device5> adapterDevice(Gpu& gpu) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device5> device; // the adapter has one, FSR's; it stays removed until everyone has let go of it
    require(SUCCEEDED(gpu.dev.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)), "the adapter");
    D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
    return device;
}
bool loseDevice(Gpu& gpu, Loss when, int delayUs = 0) {
    std::string status;
    auto up = gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(480, 270, 720, 405), status);
    require(up != nullptr, status.c_str());
    BlankInputs blank(gpu, 480, 270, 720, 405);
    if (when == Loss::AfterOne)
        require(up->evaluate(blank.in), "evaluate before the loss");
    ComPtr<ID3D12Device5> device = adapterDevice(gpu);
    require(device != nullptr, "the adapter's Direct3D 12 device");
    const auto start = Clock::now();
    std::thread remover;
    if (when == Loss::During)
        remover = std::thread([&] {
            while (Clock::now() < start + std::chrono::microseconds(delayUs))
                std::this_thread::yield();
            device->RemoveDevice();
        });
    else
        device->RemoveDevice();
    int more = 0;
    while (more < 100 && up->evaluate(blank.in)) {
        ++more;
        gpu.ctx->Flush();
        Sleep(1);
    }
    if (remover.joinable())
        remover.join();
    require(more < 100, "a lost device must end FSR");
    require(up->failure() && !up->evaluate(blank.in), "FSR must say that it has ended, and stay so");
    up.reset();
    // `device` still holds the lost one, as ray-traced water does in the game.
    up = gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(480, 270, 720, 405), status);
    require(!up && status.find("Restart the game") != std::string::npos, "FSR must ask for a restart of the game");
    device.Reset();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    require(ms < 3000, "a lost device must not hold up the renderer");
    require(SUCCEEDED(gpu.dev->GetDeviceRemovedReason()), "the renderer's own device must live on");
    gpu.read(blank.out.Get()); // Direct3D 11 must not wait for a signal that never comes
    const bool free = adapterDevice(gpu) != nullptr;
    std::printf("device lost %s (%d us): stopped after %d more evaluations, %.0f ms, lost device %s\n",
                when == Loss::BeforeTheFirst ? "before the first evaluation"
                : when == Loss::AfterOne     ? "after one evaluation"
                                             : "during the evaluations",
                delayUs, more, ms, free ? "released" : "still held");
    return free;
}
// The same through the renderer's own path: it is told once and draws at full size, and setting the mode again starts
// FSR on a new device.
void losePipeline(Gpu& gpu) {
    gsr::sr_combined::Pipeline pipeline(gpu.dev.Get(), gpu.ctx.Get());
    const gsr::sr_combined::Config config{{480, 270}, {720, 405}, 2, 0, gsr::UpscalerVendor::Fsr};
    BlankInputs blank(gpu, 480, 270, 720, 405);
    ComPtr<ID3D11ShaderResourceView> color, depth, motion;
    gpu.dev->CreateShaderResourceView(blank.color.Get(), nullptr, &color);
    gpu.dev->CreateShaderResourceView(blank.depth.Get(), nullptr, &depth);
    gpu.dev->CreateShaderResourceView(blank.motion.Get(), nullptr, &motion);
    gsr::sr_combined::Inputs in;
    in.color = color.Get();
    in.depth = depth.Get();
    in.motion = motion.Get();
    in.guides = false;
    const auto frame = [&] {
        ++in.frameIndex;
        require(pipeline.resolve(in), "a picture in every frame");
        return pipeline.outputs().srEvaluated;
    };
    require(pipeline.configure(config) && frame() && pipeline.configure(config) && frame(), "FSR in the renderer");
    adapterDevice(gpu)->RemoveDevice();
    require(!frame(), "the frame of the loss is scaled without FSR");
    require(!pipeline.configure(config), "the renderer must be told that FSR has ended");
    std::printf("the renderer's status: %s\n", pipeline.status().c_str());
    require(pipeline.configure(config) && frame(), "setting the mode again must start FSR");
}

struct Frame {
    std::string prefix;
    float jx = 0, jy = 0;
    bool reset = false;
};
struct Raw {
    uint32_t w = 0, h = 0, format = 0, bytes = 0;
    std::vector<uint8_t> data;
};
bool readRaw(const std::string& path, Raw& raw) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    uint32_t header[4];
    bool ok = std::fread(header, sizeof header, 1, f) == 1;
    if (ok) {
        raw = {header[0], header[1], header[2], header[3], {}};
        raw.data.resize(size_t{raw.w} * raw.h * raw.bytes);
        ok = std::fread(raw.data.data(), 1, raw.data.size(), f) == raw.data.size();
    }
    std::fclose(f);
    return ok;
}

// The recorded frames in order: file prefix, jitter and reset from the log.
std::vector<Frame> recordedFrames(const std::string& folder) {
    std::map<unsigned long long, Vec2> jitter;           // by epoch
    std::map<unsigned long long, unsigned long long> of; // frame -> epoch
    std::map<unsigned long long, bool> reset;            // by frame
    std::ifstream log(folder + "/log.txt");
    for (std::string line; std::getline(log, line);) {
        unsigned long long a = 0, b = 0;
        if (const size_t at = line.find("begin epoch="); at != std::string::npos) {
            const size_t j = line.find("jitter=", at);
            Vec2 v;
            if (std::sscanf(line.c_str() + at, "begin epoch=%llu", &a) == 1 && j != std::string::npos &&
                std::sscanf(line.c_str() + j, "jitter=%g,%g", &v.x, &v.y) == 2)
                jitter[a] = v;
        } else if (const size_t d = line.find("[temporal-dump] epoch "); d != std::string::npos) {
            if (std::sscanf(line.c_str() + d, "[temporal-dump] epoch %llu frame %llu", &a, &b) == 2)
                of[b] = a;
        } else if (const size_t e = line.find("[dlss-sr] f"); e != std::string::npos) {
            const size_t k = line.find("reset=", e);
            if (std::sscanf(line.c_str() + e, "[dlss-sr] f%llu", &a) == 1 && k != std::string::npos)
                reset[a] = line[k + 6] == '1';
        }
    }
    std::map<unsigned long long, Frame> found;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const std::string name = entry.path().filename().string();
        const size_t at = name.find("-prepared-depth.raw");
        unsigned long long frame = 0;
        if (at == std::string::npos || std::sscanf(name.c_str(), "f%llu", &frame) != 1 || !of.count(frame))
            continue;
        const Vec2 j = jitter[of[frame]];
        found[frame] = {folder + "/" + name.substr(0, at), j.x, j.y, reset[frame]};
    }
    std::vector<Frame> frames;
    for (auto& [number, frame] : found)
        frames.push_back(frame);
    return frames;
}

int replay(Gpu& gpu, const std::string& folder, uint32_t W, uint32_t H, const std::string& out, size_t first) {
    const std::vector<Frame> frames = recordedFrames(folder);
    require(!frames.empty(), "no recorded frames");
    Raw raw;
    require(readRaw(frames[0].prefix + "-prepared-depth.raw", raw), "read depth");
    const uint32_t w = raw.w, h = raw.h;
    std::printf("%zu frames, %ux%u -> %ux%u\n", frames.size(), w, h, W, H);
    auto color = gpu.texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    auto depth = gpu.texture(w, h, DXGI_FORMAT_R32_FLOAT, true);
    auto motion = gpu.texture(w, h, DXGI_FORMAT_R16G16_FLOAT, true);
    auto result = gpu.texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    const auto upload = [&](const std::string& prefix, std::initializer_list<const char*> stages, ID3D11Texture2D* to) {
        for (const char* stage : stages)
            if (readRaw(prefix + "-" + stage + ".raw", raw) && raw.w == w && raw.h == h) {
                gpu.ctx->UpdateSubresource(to, 0, nullptr, raw.data.data(), raw.w * raw.bytes, 0);
                return true;
            }
        return false;
    };
    std::string status;
    for (const char* name : {"fsr", "dlss"}) {
        auto up = std::strcmp(name, "dlss")
                      ? gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status)
                      : gsr::createDlssUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status);
        if (!up) {
            std::printf("%s: %s\n", name, status.c_str());
            continue;
        }
        std::filesystem::create_directories(out + "/" + name);
        for (size_t i = 0; i < frames.size(); ++i) {
            const Frame& f = frames[i];
            require(upload(f.prefix, {"water-color", "prepared-color"}, color.Get()) &&
                        upload(f.prefix, {"prepared-depth"}, depth.Get()) &&
                        upload(f.prefix, {"model-motion", "prepared-motion"}, motion.Get()),
                    "read a frame");
            gsr::Upscaler::Inputs in;
            in.color = color.Get();
            in.depth = depth.Get();
            in.mv = motion.Get();
            in.out = result.Get();
            in.jitterX = f.jx;
            in.jitterY = f.jy;
            in.reset = f.reset || i == 0;
            require(up->evaluate(in), "evaluate");
            if (i >= first) {
                char file[32];
                std::snprintf(file, sizeof file, "/%03zu.ppm", i);
                writePpm(out + "/" + name + file, gpu.read(result.Get()));
            }
        }
        std::printf("%s: %s\n", name, up->name().c_str());
    }
    gsr::dlssShutdown(gpu.dev.Get());
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        Gpu gpu;
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        ComPtr<IDXGIAdapter> adapter; // GSR_D3D11_ADAPTER as in the game, for a PC with a second graphics unit
        if (const char* index = std::getenv("GSR_D3D11_ADAPTER")) {
            ComPtr<IDXGIFactory1> factory;
            require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
                        SUCCEEDED(factory->EnumAdapters(static_cast<UINT>(std::atoi(index)), &adapter)),
                    "GSR_D3D11_ADAPTER names no adapter");
        }
        if (FAILED(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                     nullptr, 0, &level, 1, D3D11_SDK_VERSION, &gpu.dev, nullptr, &gpu.ctx))) {
            std::puts("skipped: no Direct3D 11 GPU");
            return 77;
        }
        if (adapter) {
            DXGI_ADAPTER_DESC desc{};
            adapter->GetDesc(&desc);
            std::printf("adapter: %ls\n", desc.Description);
        }
        std::string status;
        if (!gsr::fsrAvailable(gpu.dev.Get(), status)) {
            std::printf("skipped: %s\n", status.c_str());
            return 77;
        }
        if (argc >= 6 && !std::strcmp(argv[1], "time"))
            return timeRun(gpu, static_cast<uint32_t>(std::atoi(argv[2])), static_cast<uint32_t>(std::atoi(argv[3])),
                           static_cast<uint32_t>(std::atoi(argv[4])), static_cast<uint32_t>(std::atoi(argv[5])),
                           argc > 6 ? static_cast<uint32_t>(std::atoi(argv[6])) : 600);
        if (argc >= 6 && !std::strcmp(argv[1], "replay"))
            return replay(gpu, argv[2], static_cast<uint32_t>(std::atoi(argv[3])),
                          static_cast<uint32_t>(std::atoi(argv[4])), argv[5],
                          argc > 6 ? static_cast<size_t>(std::atoi(argv[6])) : 0);
        const std::string step = argc >= 3 && !std::strcmp(argv[1], "step") ? argv[2] : "";
        const auto lifeCycle = [&](const std::string& which) {
            if (which == "close") {
                auto up = gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(480, 270, 720, 405), status);
                BlankInputs blank(gpu, 480, 270, 720, 405);
                require(up && up->evaluate(blank.in), status.c_str());
            } else if (which == "switch") {
                switchWhileBusy(gpu);
                gsr::dlssShutdown(gpu.dev.Get()); // NGX does not survive the end of the process without it
            } else if (which == "lost-after") {
                require(loseDevice(gpu, Loss::AfterOne), "FSR must let go of the lost device");
            } else if (which == "lost-before") {
                require(loseDevice(gpu, Loss::BeforeTheFirst), "FSR must let go of the lost device");
            } else if (which == "lost-pipeline") {
                losePipeline(gpu);
            } else if (which == "lost-during") { // the first evaluation takes some milliseconds
                const int only = argc >= 4 ? std::atoi(argv[3]) : -1;
                for (int delayUs = std::max(only, 0); delayUs <= (only < 0 ? 6000 : only); delayUs += 400)
                    if (!loseDevice(gpu, Loss::During, delayUs))
                        break;
            }
        };
        if (!step.empty()) {
            lifeCycle(step);
            std::printf("step %s done\n", step.c_str());
            return 0;
        }
        const std::string dump = argc >= 3 && !std::strcmp(argv[1], "dump") ? argv[2] : "";

        constexpr uint32_t w = 480, h = 270, W = 720, H = 405, kFrames = 40;
        Run run{gpu, {{2.3f, -1.1f}, {-1.7f, 0.9f}, static_cast<float>(W), static_cast<float>(H)}, w, h, W, H};
        const Picture want = truth(run.scene, W, H, kFrames - 1);
        auto fresh = [&] {
            auto up = gsr::createFsrUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status);
            require(up != nullptr, status.c_str());
            return up;
        };
        auto save = [&](const char* name, const Picture& p) {
            if (!dump.empty())
                writePpm(dump + "/" + name + ".ppm", p);
        };
        auto up = fresh();
        std::printf("%s\n", up->name().c_str());
        const Picture good = run.play(*up, 0, kFrames);
        const double best = psnr(good, want);
        save("truth", want);
        save("fsr", good);
        const Picture single = run.play(*fresh(), kFrames - 1, 1);
        const double one = psnr(single, want);
        save("fsr-one-frame", single);
        std::printf("psnr: 40 frames %.2f dB, one frame %.2f dB\n", best, one);
        require(best > one + 1.0, "accumulation must beat a single frame");
        for (const Signs signs : {Signs{-1, 1}, Signs{1, -1}, Signs{0, 1}, Signs{1, 0}}) {
            const double value = psnr(run.play(*fresh(), 0, kFrames, signs), want);
            std::printf("psnr: jitter x %+.0f, motion x %+.0f: %.2f dB\n", signs.jitter, signs.motion, value);
            require(best > value + 0.5, "the renderer's jitter and motion signs must be the right ones");
        }
        // A cut: other content before it must not shine through.
        Run cut = run;
        cut.scene.pan = {-3, 2};
        cut.play(*up, 500, 8);
        const double afterCut = psnr(run.play(*up, kFrames - 1, 1), want);
        std::printf("psnr: first frame after a reset %.2f dB\n", afterCut);
        require(std::fabs(afterCut - one) < 0.3, "a reset must drop the history");
        // Textures that are not shared go through copies and give the same picture.
        Run copies = run;
        copies.shared = false;
        const double copied = psnr(copies.play(*fresh(), 0, kFrames), want);
        std::printf("psnr: without shared textures %.2f dB\n", copied);
        require(std::fabs(copied - best) < 0.05, "the copy path must give the same picture");
        if (auto dlss = gsr::createDlssUpscaler(gpu.dev.Get(), gpu.ctx.Get(), describe(w, h, W, H), status)) {
            const Picture p = run.play(*dlss, 0, kFrames);
            save("dlss", p);
            std::printf("psnr: %s: %.2f dB\n", dlss->name().c_str(), psnr(p, want));
        }
        up.reset(); // the last checks take away the device that all FSR upscalers share
        for (const char* which : {"switch", "lost-after", "lost-before", "lost-pipeline", "lost-during"})
            lifeCycle(which);
        std::puts("PASS");
        return 0;
    } catch (const Failed& e) {
        std::printf("FAIL: %s\n", e.what());
        return 1;
    } // anything else ends the process, as it would end the game
}
