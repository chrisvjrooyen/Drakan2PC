// Frame generation on a scene whose motion is known: a wall that slides past the camera, a box that moves the other way
// in front of it and a HUD that stands still, sent through the real presenter (present12.h) and a vendor library. The
// screen is recorded with desktop duplication and every image is measured: where the wall and the box are compared with
// the game frame named by the HUD's bar code, and how much the HUD changed. A tool for a developer with the vendor
// libraries at hand, not a ctest: it opens a window and needs a graphics card that can generate frames.
//
//   gsr_framegen_scene dlss|fsr <multiplier> <game fps> <seconds> [folder for pictures]
//
// "<slow>,<fast>" as game fps: only the pacing. The game runs at the slow rate for 2 s, then it could make the fast one
// (0 = as fast as it can); the rate it really gets is printed for every half second.
//
// Options behind these: --screen covers the whole screen without a frame, as the game does; --driven numbers and marks
// the frames as the game's threads do, --driven=<n> from a simulation thread that runs n frames ahead;
// --lose=<microseconds> removes the Direct3D 12 device that long after a running frame began, and checks that the
// presenter ends with a reason, that Direct3D 11 can take the window back and that frame generation can be switched on
// again or says why not.
#include "present12.h"

#include <gsr/latency.h>
#include "gs_texup.h"

#include <d3dcompiler.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace gsr::framegen;
using Clock = std::chrono::steady_clock;

namespace {
constexpr float kWallStep = 12, kBoxStep = 20; // window pixels per game frame: the wall goes left, the box right
constexpr float kNear = 0.1f, kWallZ = 20, kBoxZ = 2, kP00 = 1.2f;
constexpr int kBoxY = 200, kBoxSize = 120, kHudX = 500, kHudY = 420, kHudW = 280, kHudH = 90;

const char* kScene = R"(
cbuffer C : register(b0) { float wall, box, frame, hud; float2 window, guides; float2 wallMotion, boxMotion; float2 depths; };
float3 wallColor(float u, float y)
{
    float l = 0.5 + 0.2 * sin(u * 0.05) + 0.15 * sin(u * 0.083 + 1) + 0.1 * sin(u * 0.21 + 2);
    return l * (fmod(floor(y / 40), 2) ? float3(1, 1, 1) : float3(0.8, 0.85, 1));
}
bool inBox(float2 p) { return p.x >= box && p.x < box + 120 && p.y >= 200 && p.y < 320; }
float4 color(float4 pos : SV_Position) : SV_Target
{
    float2 p = pos.xy;
    float3 c = inBox(p) ? float3(0.1, 0.9, 0.1) : wallColor(p.x + wall, p.y);
    if (hud > 0)
    {
        if (p.y < 16 && p.x < 256)
            c = (uint(frame) >> uint(p.x / 16)) & 1u ? 1 : 0;
        if (p.x >= 500 && p.x < 780 && p.y >= 420 && p.y < 510)
            c = fmod(floor(p.x / 6) + floor(p.y / 10), 2) ? float3(0.9, 0.1, 0.1) : float3(0.1, 0.1, 0.4);
    }
    return float4(c, 1);
}
void guide(float4 pos : SV_Position, out float depth : SV_Target0, out float2 motion : SV_Target1)
{
    bool b = inBox(pos.xy * window / guides);
    depth = b ? depths.y : depths.x;
    motion = b ? boxMotion : wallMotion;
}
float4 full(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }
)";
struct Constants {
    float wall, box, frame, hud, window[2], guides[2], wallMotion[2], boxMotion[2], depths[2], pad[2];
};

float wallAt(uint32_t frame) {
    return frame * kWallStep;
}
float boxAt(uint32_t frame) {
    return 60 + std::fmod(frame * kBoxStep, 1000.0f);
}

struct Shot {
    uint32_t accumulated = 0;
    std::vector<uint8_t> bgra;
};

// Records the window's part of the desktop on its own device.
class Recorder {
public:
    bool start(IDXGIAdapter1* adapter, HWND window, uint32_t w, uint32_t h, size_t most) {
        m_w = w;
        m_h = h;
        m_most = most;
        if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &m_device, nullptr, &m_context)))
            return false;
        const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        ComPtr<IDXGIOutput> output;
        for (UINT i = 0; SUCCEEDED(adapter->EnumOutputs(i, &output)); ++i) {
            DXGI_OUTPUT_DESC desc{};
            output->GetDesc(&desc);
            if (desc.Monitor != monitor)
                continue;
            output.As(&m_output);
            if (FAILED(m_output->DuplicateOutput(m_device.Get(), &m_copy)))
                return false;
            POINT origin{0, 0};
            ClientToScreen(window, &origin);
            m_x = origin.x - desc.DesktopCoordinates.left;
            m_y = origin.y - desc.DesktopCoordinates.top;
        }
        if (!m_copy)
            return false;
        m_thread = std::thread([this] { run(); });
        return true;
    }
    std::vector<Shot> stop() {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        m_copy.Reset();
        for (const auto& [hr, count] : m_failures)
            std::printf("  desktop duplication: %u times 0x%08lx\n", count, static_cast<unsigned long>(hr));
        return std::move(m_shots);
    }

private:
    void run() {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = m_w;
        desc.Height = m_h;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        while (!m_stop && m_shots.size() < m_most) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            if (const HRESULT hr = m_copy->AcquireNextFrame(100, &info, &resource); FAILED(hr)) {
                ++m_failures[hr];
                if (hr == DXGI_ERROR_ACCESS_LOST) { // another swap chain took the screen over
                    m_copy.Reset();
                    while (!m_stop && FAILED(m_output->DuplicateOutput(m_device.Get(), &m_copy)))
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    if (!m_copy)
                        return;
                }
                continue;
            }
            if (info.AccumulatedFrames) {
                ComPtr<ID3D11Texture2D> image, staging;
                resource.As(&image);
                m_device->CreateTexture2D(&desc, nullptr, &staging);
                const D3D11_BOX box{UINT(m_x), UINT(m_y), 0, UINT(m_x) + m_w, UINT(m_y) + m_h, 1};
                m_context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, image.Get(), 0, &box);
                D3D11_MAPPED_SUBRESOURCE map{};
                if (SUCCEEDED(m_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                    Shot shot;
                    shot.accumulated = info.AccumulatedFrames;
                    shot.bgra.resize(size_t(m_w) * m_h * 4);
                    for (uint32_t y = 0; y < m_h; ++y)
                        std::memcpy(&shot.bgra[size_t(y) * m_w * 4],
                                    static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, m_w * 4);
                    m_context->Unmap(staging.Get(), 0);
                    m_shots.push_back(std::move(shot));
                }
            }
            m_copy->ReleaseFrame();
        }
    }
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<IDXGIOutput1> m_output;
    ComPtr<IDXGIOutputDuplication> m_copy;
    std::map<HRESULT, unsigned> m_failures;
    uint32_t m_w = 0, m_h = 0;
    int m_x = 0, m_y = 0;
    size_t m_most = 0;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    std::vector<Shot> m_shots;
};

double wallLight(double u) {
    return 0.5 + 0.2 * std::sin(u * 0.05) + 0.15 * std::sin(u * 0.083 + 1) + 0.1 * std::sin(u * 0.21 + 2);
}

int measure(const std::vector<Shot>& shots, uint32_t w, const std::string& folder, uint32_t h) {
    std::printf("  shot  game frame   wall moved  (of %.0f)   box moved  (of %.0f)   HUD error\n", kWallStep, kBoxStep);
    std::map<int, int> histogram; // wall position in tenths of a step behind the frame of the bar code
    int written = 0, measured = 0;
    double worstHud = 0;
    for (size_t i = 0; i < shots.size(); ++i) {
        const auto& s = shots[i].bgra;
        const auto at = [&](uint32_t x, uint32_t y) { return &s[(size_t(y) * w + x) * 4]; };
        uint32_t frame = 0;
        for (uint32_t bit = 0; bit < 16; ++bit)
            frame |= (at(bit * 16 + 8, 8)[1] > 127 ? 1u : 0u) << bit;
        if (!frame && i)
            continue;
        double best = 1e30, moved = 0;
        for (double d = -2 * kWallStep; d <= 2 * kWallStep; d += 0.25) {
            double sum = 0;
            for (uint32_t x = 64; x < w - 64; x += 3) {
                const double e = wallLight(x + 0.5 + wallAt(frame) + d) - at(x, 620)[2] / 255.0;
                sum += e * e;
            }
            if (sum < best)
                best = sum, moved = d;
        }
        double left = -1;
        for (uint32_t x = 1; x < w; ++x)
            if (at(x, kBoxY + 60)[1] - at(x, kBoxY + 60)[2] > 100) {
                left = x;
                break;
            }
        double hud = 0;
        for (int y = kHudY + 2; y < kHudY + kHudH - 2; ++y)
            for (int x = kHudX + 2; x < kHudX + kHudW - 2; ++x) {
                const bool red = (x / 6 + y / 10) % 2 != 0;
                hud += std::abs(at(x, y)[2] / 255.0 - (red ? 0.9 : 0.1)) +
                       std::abs(at(x, y)[0] / 255.0 - (red ? 0.1 : 0.4));
            }
        hud /= 2.0 * (kHudH - 4) * (kHudW - 4);
        worstHud = std::max(worstHud, hud);
        ++measured;
        ++histogram[int(std::lround(moved / kWallStep * 10))];
        if (i >= 20 && i < 44)
            std::printf("  %4zu  %10u   %10.2f             %9.1f               %.4f\n", i, frame, moved,
                        left < 0 ? 0.0 : left - boxAt(frame), hud);
        if (!folder.empty() && (!i || i >= 20) && written < 7) {
            std::vector<uint32_t> rgba(size_t(w) * h);
            for (size_t p = 0; p < rgba.size(); ++p)
                rgba[p] = 0xff000000u | uint32_t(s[p * 4]) << 16 | uint32_t(s[p * 4 + 1]) << 8 | s[p * 4 + 2];
            gsr::texup::writePngRGBA(folder + "/scene-" + std::to_string(i) + ".png", rgba.data(), w, h);
            ++written;
        }
    }
    std::printf("  wall position in game frames relative to the HUD's frame: ");
    for (const auto& [tenth, count] : histogram)
        std::printf(" %+.1f:%d", tenth / 10.0, count);
    std::printf("\n  %d of %zu recorded images measured, worst HUD error %.4f\n", measured, shots.size(), worstHud);
    return measured;
}
} // namespace

int main(int argc, char** argv) {
    bool wholeScreen = false, driven = false;
    int loseUs = -1, ahead = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option.rfind("--", 0) != 0)
            continue;
        wholeScreen |= option == "--screen";
        driven |= option.rfind("--driven", 0) == 0;
        if (option.rfind("--driven=", 0) == 0)
            ahead = std::atoi(option.c_str() + 9);
        if (option.rfind("--lose=", 0) == 0)
            loseUs = std::atoi(option.c_str() + 7);
        std::rotate(argv + i, argv + i + 1, argv + argc);
        --argc;
        --i;
    }
    if (argc < 5) {
        std::printf("gsr_framegen_scene dlss|fsr <multiplier> <game fps> <seconds> [folder for pictures]\n");
        return 2;
    }
    const bool dlss = std::string(argv[1]) == "dlss";
    std::setvbuf(stdout, nullptr, _IONBF, 0); // in order with the messages of the libraries
    const uint32_t multiplier = uint32_t(std::atoi(argv[2]));
    double fps = std::atof(argv[3]);
    const double seconds = std::atof(argv[4]);
    const char* const later = std::strchr(argv[3], ',');
    const std::string folder = argc > 5 ? argv[5] : "";
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    DXGI_ADAPTER_DESC1 adapterDesc{};
    adapter->GetDesc1(&adapterDesc);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context)))
        return 1;

    auto library = dlss ? createStreamlineLibrary() : createFsrLibrary();
    auto t0 = Clock::now();
    const auto ms = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); };
    std::thread([&] { library->load(adapterDesc.AdapterLuid); }).join();
    const Support support = library->support();
    std::printf("%s on %ls: %s, up to %ux (%.0f ms)\n", argv[1], adapterDesc.Description,
                support.available ? "available" : support.reason.c_str(), support.maxMultiplier, ms());
    std::string status;
    Generator12* generator = support.available ? library->generator(status) : nullptr;
    if (!generator) {
        std::printf("no generator: %s\n", status.c_str());
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"gsr_framegen_scene";
    RegisterClassW(&wc);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    uint32_t w = wholeScreen ? uint32_t(GetSystemMetrics(SM_CXSCREEN)) : 1280,
             h = wholeScreen ? uint32_t(GetSystemMetrics(SM_CYSCREEN)) : 720;
    const int corner = wholeScreen ? 0 : 80;
    HWND window = CreateWindowExW(wholeScreen ? 0 : WS_EX_TOPMOST, wc.lpszClassName, L"frame generation scene",
                                  WS_POPUP, corner, corner, int(w), int(h), nullptr, nullptr, wc.hInstance, nullptr);
    const HWND before = GetForegroundWindow(); // gets the focus back at the end
    ShowWindow(window, SW_SHOW);
    // DLSS generates only for the window with the focus. A background program may take it only while it shares the
    // input state of the window that has it.
    const DWORD other = before ? GetWindowThreadProcessId(before, nullptr) : 0;
    const bool attached =
        other && other != GetCurrentThreadId() && AttachThreadInput(GetCurrentThreadId(), other, TRUE);
    BringWindowToTop(window);
    SetForegroundWindow(window);
    if (attached)
        AttachThreadInput(GetCurrentThreadId(), other, FALSE);
    std::printf("window focus: %s\n", GetForegroundWindow() == window ? "yes" : "NO");

    const auto shader = [&](const char* entry, const char* target) {
        ComPtr<ID3DBlob> code, errors;
        if (FAILED(D3DCompile(kScene, std::strlen(kScene), nullptr, nullptr, nullptr, entry, target, 0, 0, &code,
                              &errors)))
            std::printf("%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "no compiler");
        return code;
    };
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> psColor, psGuide;
    ComPtr<ID3D11Buffer> cb;
    const auto vsCode = shader("full", "vs_5_0"), colorCode = shader("color", "ps_5_0"),
               guideCode = shader("guide", "ps_5_0");
    if (!vsCode || !colorCode || !guideCode)
        return 1;
    device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(colorCode->GetBufferPointer(), colorCode->GetBufferSize(), nullptr, &psColor);
    device->CreatePixelShader(guideCode->GetBufferPointer(), guideCode->GetBufferSize(), nullptr, &psGuide);
    const CD3D11_BUFFER_DESC cbDesc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
    device->CreateBuffer(&cbDesc, nullptr, &cb);

    int result = 0;
    uint32_t frame = 100; // never 0: the bar code of a black image
    uint64_t number = 0;
    const auto play = [&](Presenter12& presenter, double playSeconds, bool record) {
        const Size guides{w / 2, h / 2};
        Recorder recorder;
        const bool recording = record && recorder.start(adapter.Get(), window, w, h, 240);
        if (record && !recording)
            std::printf("the desktop could not be recorded\n");
        const uint64_t before = gsr::latency::generatedFrames();
        uint32_t presents = 0, dropped = 0;
        double inPresent = 0, longest = 0;
        uint64_t previousEpoch = 0;
        const auto begin = Clock::now();
        auto next = begin, lastStart = begin, half = begin;
        uint32_t halfPresents = 0;
        const auto cpu = [] {
            FILETIME t[4]{};
            GetProcessTimes(GetCurrentProcess(), &t[0], &t[1], &t[2], &t[3]);
            const auto value = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) * 1e-7; };
            return value(t[2]) + value(t[3]);
        };
        const double cpuBefore = cpu();
        std::mutex queueMutex;
        std::condition_variable queueChanged;
        int queued = 0;
        bool simulationEnds = false;
        std::thread simulation;
        if (ahead > 0 && fps > 0)
            simulation = std::thread([&] {
                auto due = Clock::now();
                for (;;) {
                    due += std::chrono::nanoseconds(int64_t(1e9 / fps));
                    std::this_thread::sleep_until(due);
                    gsr::latency::simulationDone();
                    {
                        std::unique_lock lock(queueMutex);
                        queueChanged.wait(lock, [&] { return queued < ahead || simulationEnds; });
                        if (simulationEnds)
                            return;
                        ++queued;
                    }
                    queueChanged.notify_all();
                    gsr::latency::simulationNext();
                }
            });
        while (std::chrono::duration<double>(Clock::now() - begin).count() < playSeconds) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
            if (simulation.joinable()) {
                std::unique_lock lock(queueMutex);
                if (!queueChanged.wait_for(lock, std::chrono::milliseconds(200), [&] { return queued > 0; }))
                    continue;
                --queued;
                lock.unlock();
                queueChanged.notify_all();
            } else if (fps > 0) {
                next += std::chrono::nanoseconds(int64_t(1e9 / fps));
                std::this_thread::sleep_until(next);
            } else if (HANDLE wait = presenter.waitHandle()) {
                WaitForSingleObject(wait, 100);
                CloseHandle(wait);
            }
            ++frame;
            if (driven && !simulation.joinable()) { // the flip: the frame goes to the renderer and the next one begins
                gsr::latency::simulationDone();
                gsr::latency::simulationNext();
            }
            const auto start = Clock::now();
            Constants c{wallAt(frame),
                        boxAt(frame),
                        float(frame),
                        0,
                        {float(w), float(h)},
                        {float(guides.width), float(guides.height)},
                        {kWallStep / 2, 0},
                        {-kBoxStep / 2, 0},
                        {kNear / kWallZ, kNear / kBoxZ},
                        {}};
            const auto draw = [&](ID3D11PixelShader* ps, std::initializer_list<ID3D11RenderTargetView*> targets,
                                  Size s) {
                const D3D11_VIEWPORT vp{0, 0, float(s.width), float(s.height), 0, 1};
                context->UpdateSubresource(cb.Get(), 0, nullptr, &c, 0, 0);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(vs.Get(), nullptr, 0);
                context->PSSetShader(ps, nullptr, 0);
                context->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
                context->RSSetViewports(1, &vp);
                context->OMSetRenderTargets(UINT(targets.size()), targets.begin(), nullptr);
                context->Draw(3, 0);
                context->OMSetRenderTargets(0, nullptr, nullptr);
            };
            Presenter12::WorldTargets targets;
            const uint64_t epoch = frame;
            if (presenter.beginWorld(guides, targets)) {
                draw(psColor.Get(), {targets.hudless}, {w, h});
                draw(psGuide.Get(), {targets.depth, targets.motion}, guides);
                Presenter12::WorldInfo info;
                info.epoch = epoch;
                info.previousEpoch = epoch - 1;
                info.view = {0, 0, w, h};
                info.guides = guides;
                info.motionScale[0] = 1.0f / guides.width;
                info.motionScale[1] = 1.0f / guides.height;
                auto& k = info.camera;
                const float aspect = float(w) / float(h), p11 = kP00 * aspect;
                const float slide = kWallStep * 2 * kWallZ / (float(w) * kP00); // camera to the right
                const float project[16] = {kP00, 0, 0, 0, 0, p11, 0, 0, 0, 0, 0, 1, 0, 0, kNear, 0};
                const float back[16] = {1 / kP00, 0, 0, 0, 0, 1 / p11, 0, 0, 0, 0, 0, 1 / kNear, 0, 0, 1, 0};
                std::copy(std::begin(project), std::end(project), k.currentViewToClip);
                std::copy(std::begin(back), std::end(back), k.clipToCameraView);
                for (int i = 0; i < 4; ++i)
                    k.clipToPrevClip[i * 5] = k.prevClipToClip[i * 5] = 1;
                k.clipToPrevClip[8] = kP00 * slide / kNear;
                k.prevClipToClip[8] = -k.clipToPrevClip[8];
                k.cameraPosition[0] = slide * frame;
                k.cameraUp[1] = k.cameraRight[0] = k.cameraForward[2] = 1;
                k.nearPlane = kNear;
                k.farPlane = 3.4e38f;
                k.infiniteFar = true;
                k.verticalFov = 2 * std::atan(1 / p11);
                k.aspectRatio = aspect;
                presenter.endWorld(info);
            }
            ID3D11RenderTargetView* image = presenter.windowImage();
            if (!image) {
                ++dropped;
                if (presenter.failure().empty())
                    continue;
            }
            if (!image) { // lost: no image comes back
                result = 1;
                break;
            }
            c.hud = 1;
            draw(psColor.Get(), {image}, {w, h});
            GeneratorFrame out;
            uint64_t latched = 0;
            if (driven) {
                gsr::latency::worldStarted();
                latched = gsr::latency::frameRendered();
            }
            out.number = frameNumber(number, latched, driven, false);
            number = out.number.value;
            out.generate = presenter.world(epoch) != nullptr;
            out.multiplier = multiplier;
            out.reset = previousEpoch + 1 != epoch;
            previousEpoch = epoch;
            out.frameMs = std::clamp(std::chrono::duration<float, std::milli>(start - lastStart).count(), 1.0f, 100.0f);
            lastStart = start;
            presenter.present(out, epoch, false);
            const double took = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            inPresent += took;
            longest = std::max(longest, took);
            ++presents;
            if (later && std::chrono::duration<double>(Clock::now() - half).count() >= 0.5) {
                std::printf(" %.0f",
                            (presents - halfPresents) / std::chrono::duration<double>(Clock::now() - half).count());
                half = Clock::now();
                halfPresents = presents;
            }
            if (const std::string why = presenter.failure(); !why.empty()) {
                std::printf("FAILED: %s\n", why.c_str());
                result = 1;
                break;
            }
        }
        const double ran = std::chrono::duration<double>(Clock::now() - begin).count();
        if (simulation.joinable()) {
            {
                std::lock_guard lock(queueMutex);
                simulationEnds = true;
            }
            queueChanged.notify_all();
            simulation.join();
        }
        const double cores = (cpu() - cpuBefore) / ran;
        if (later)
            std::printf("  (game frames/s, every half second)\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const uint64_t made = gsr::latency::generatedFrames() - before;
        std::printf("%ux%u: %.1f game frames/s, %.1f generated/s, %u dropped, render thread %.2f ms per frame (longest "
                    "%.1f), %.2f CPU cores  %s\n",
                    w, h, presents / ran, double(made) / ran, dropped, inPresent / std::max(1u, presents), longest,
                    cores, presenter.generator().diagnosis().c_str());
        if (recording)
            measure(recorder.stop(), w, folder, h);
    };
    const auto create = [&] {
        t0 = Clock::now();
        auto presenter = Presenter12::create({window, {w, h}, device.Get(), context.Get()}, *generator, status);
        std::printf("presenter: %s (%.0f ms)\n", presenter ? "ok" : status.c_str(), ms());
        return presenter;
    };
    {
        auto presenter = create();
        if (!presenter)
            return 1;
        if (later) {
            play(*presenter, 2.0, false);
            fps = std::atof(later + 1);
            play(*presenter, seconds, false);
            return result;
        }
        play(*presenter, 1.0, false);
        if (loseUs >= 0) {
            ComPtr<ID3D12Device5> lost;
            generator->device()->QueryInterface(IID_PPV_ARGS(&lost));
            std::thread remover([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                const auto until = Clock::now() + std::chrono::microseconds(loseUs);
                while (Clock::now() < until)
                    std::this_thread::yield();
                lost->RemoveDevice();
            });
            t0 = Clock::now();
            play(*presenter, 3.0, false); // ends by itself at the failure
            const double noticed = ms() - 300;
            remover.join();
            lost.Reset();
            const std::string why = presenter->failure();
            t0 = Clock::now();
            presenter.reset();
            std::printf("device lost: noticed after %.0f ms (%s), released in %.0f ms, Direct3D 11 0x%08lx\n", noticed,
                        why.c_str(), ms(), static_cast<unsigned long>(device->GetDeviceRemovedReason()));
            result =
                !why.empty() && noticed < 1000 && ms() < 3000 && SUCCEEDED(device->GetDeviceRemovedReason()) ? 0 : 1;
        } else {
            play(*presenter, seconds, true);
        }
        if (presenter && !wholeScreen) {
            w = 1600, h = 900;
            SetWindowPos(window, nullptr, 0, 0, int(w), int(h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            t0 = Clock::now();
            const bool resized = presenter->resize({w, h}, status);
            std::printf("resize: %s (%.0f ms)\n", resized ? "ok" : status.c_str(), ms());
            play(*presenter, 1.0, false);
            t0 = Clock::now();
            presenter.reset();
            std::printf("released (%.0f ms)\n", ms());
        }
    }
    // Off and on again: the window must take a Direct3D 11 flip-model swap chain in between.
    {
        ComPtr<IDXGISwapChain1> chain;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        const HRESULT hr = factory->CreateSwapChainForHwnd(device.Get(), window, &desc, nullptr, nullptr, &chain);
        std::printf("Direct3D 11 swap chain on the same window: 0x%08lx\n", static_cast<unsigned long>(hr));
        if (FAILED(hr) || FAILED(chain->Present(0, 0)))
            result = 1;
        chain.Reset();
        context->ClearState();
        context->Flush();
    }
    generator = library->generator(status);
    if (!generator && loseUs >= 0)
        std::printf("not again: %s\n", status.c_str());
    else if (auto presenter = generator ? create() : nullptr)
        play(*presenter, 1.0, false);
    else
        result = 1;
    library->shutdown();
    if (before && GetForegroundWindow() == window)
        SetForegroundWindow(before);
    DestroyWindow(window);
    std::printf(result ? "FAILED\n" : "done\n");
    return result;
}
