#include "ps2_alias_watch.h"
#include "drakan_software_frame_clock.h"
#include "ps2_runtime.h"
#include "input/CpuAffinity.h"
#include "input/ThreadBoost.h"
#include "ps2_vu1_batch.h"
#include "drakan_card_root.h"
#include "drakan_config.h"
#include "drakan_issue.h"
#include "drakan_null_call_recovery.h"
#include "drakan_present_clock.h"
#include "drakan_region.h"
#include "drakan_settings_host.h"
#if defined(__ANDROID__)
#include "drakan_android_touch.h"
#include "drakan_widescreen.h"
#endif
#if defined(PS2X_HAVE_GSR)
#include "drakan_window.h"
#endif
#if defined(_WIN32)
#include "drakan_fpsmeter.h"
#include "drakan_log.h"
// kernel32 (no <windows.h> here: its macros collide with raylib's names)
extern "C" __declspec(dllimport) int __stdcall SetThreadStackGuarantee(unsigned long* stackSizeInBytes);
#endif
void drakanShutdownAudio(); // drakan_overrides.cpp
void drakanShutdownHle(PS2Runtime& runtime);
void ps2PollHostPad(); // Window thread snapshot for the portable libpad backend.
#include <cctype>
#include <cstdio>
#include "ps2_perf.h"
#include "ps2_run_diagnostics.h"
#include "vu/ps2_vu1_check.h"
#include "vu/ps2_vu1_gpu_live.h"
#include "gsr/vertex_path.h"
#include "runtime/ps2_readback.h"
#include "runtime/ps2_render_queue.h"
#include "runtime/ps2_vu1_async.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_capture.h"
#include "gs/gs_direct_path.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "ps2_host_backend.h"
#include "ps2_iop_host.h"
#include "ps2x/iop/iop_subsystem.h"

#include <iostream>
#include <stdexcept>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <chrono>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <sstream>
#include <iomanip>
#include <cstdlib>
#if defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
#include <rlgl.h>
#include "drakan_web_input.h"
#endif

namespace ps2_stubs {
void resetSifState();
}

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RETAIL_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;
#endif
struct ElfHeader {
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader {
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};

namespace {
constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;

constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

struct DispatchHistory {
    std::array<uint32_t, 64> pcs{};
    uint32_t next = 0u;
    bool wrapped = false;
};

thread_local DispatchHistory g_dispatchHistory;

bool computeFileCrc32(const std::string& path, uint32_t& crcOut) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return false;
    }

    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> values{};
        for (uint32_t i = 0; i < values.size(); ++i) {
            uint32_t value = i;
            for (uint32_t bit = 0; bit < 8; ++bit) {
                value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
            }
            values[i] = value;
        }
        return values;
    }();

    uint32_t crc = 0xFFFFFFFFu;
    std::array<uint8_t, 16 * 1024> buffer{};
    while (file.good()) {
        file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = file.gcount();
        for (std::streamsize i = 0; i < count; ++i) {
            crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
        }
    }
    if (file.bad()) {
        return false;
    }
    crcOut = ~crc;
    return true;
}

void pushDispatchPc(uint32_t pc) {
    DispatchHistory& h = g_dispatchHistory;
    h.pcs[h.next] = pc;
    h.next = (h.next + 1u) % static_cast<uint32_t>(h.pcs.size());
    if (h.next == 0u) {
        h.wrapped = true;
    }
}

std::string formatDispatchHistory() {
    const DispatchHistory& h = g_dispatchHistory;
    const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
    if (count == 0u) {
        return "(empty)";
    }

    std::ostringstream oss;
    bool first = true;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
        if (!first) {
            oss << " -> ";
        }
        first = false;
        oss << "0x" << std::hex << h.pcs[idx];
    }
    return oss.str();
}

uint32_t selectExceptionVector(const R5900Context* ctx, bool tlbRefill) {
    if (ctx->cop0_status & COP0_STATUS_BEV) {
        return EXCEPTION_VECTOR_BOOT;
    }
    return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
}

void seedVu0IdleSuccess(R5900Context* ctx) {
    if (!ctx) {
        return;
    }

    ctx->vu0_clip_flags = 0;
    ctx->vu0_clip_flags2 = 0;
    ctx->vu0_mac_flags = 0;
    ctx->vu0_status = 0;
    ctx->vu0_q = 1.0f;
    ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
    ctx->vu0_vpu_stat = 0;
    ctx->vu0_vpu_stat2 = 0;
}

void copyVu0ContextToState(const R5900Context* ctx, VU1State& state) {
    std::memset(&state, 0, sizeof(state));

    for (uint32_t i = 0; i < 32u; ++i) {
        _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
    }
    for (uint32_t i = 0; i < 16u; ++i) {
        state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
    }

    _mm_storeu_ps(state.acc, ctx->vu0_acc);
    state.q = ctx->vu0_q;
    state.p = ctx->vu0_p;
    state.i = ctx->vu0_i;
    alignas(16) uint32_t rWords[4]{};
    _mm_storeu_si128(reinterpret_cast<__m128i*>(rWords), _mm_castps_si128(ctx->vu0_r));
    state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
    state.pc = ctx->vu0_pc;
    state.mac = ctx->vu0_mac_flags;
    state.clip = ctx->vu0_clip_flags;
    state.status = ctx->vu0_status;
    state.itop = ctx->vu0_itop;
    state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
    state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

    state.vf[0][0] = 0.0f;
    state.vf[0][1] = 0.0f;
    state.vf[0][2] = 0.0f;
    state.vf[0][3] = 1.0f;
    state.vi[0] = 0;
}

void copyVu0StateToContext(const VU1State& state, R5900Context* ctx) {
    for (uint32_t i = 0; i < 32u; ++i) {
        ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
    }
    for (uint32_t i = 0; i < 16u; ++i) {
        ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
    }

    ctx->vu0_acc = _mm_loadu_ps(state.acc);
    ctx->vu0_q = state.q;
    ctx->vu0_p = state.p;
    ctx->vu0_i = state.i;
    ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
    ctx->vu0_mac_flags = state.mac;
    ctx->vu0_clip_flags = state.clip;
    ctx->vu0_clip_flags2 = state.clip;
    ctx->vu0_status = static_cast<uint16_t>(state.status);
    ctx->vu0_itop = state.itop;
    ctx->vu0_pc = state.pc;
    ctx->vu0_tpc = state.pc;
    ctx->vu0_vpu_stat =
        (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
    ctx->vu0_vpu_stat2 = 0;

    ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    ctx->vi[0] = 0;
}

void raiseCop0Exception(R5900Context* ctx, uint32_t exceptionCode, bool tlbRefill = false) {
    if (ctx->in_delay_slot) {
        ctx->cop0_epc = ctx->branch_pc;
        ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                          ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) | COP0_CAUSE_BD;
    } else {
        ctx->cop0_epc = ctx->pc;
        ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                          ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
    }

    ctx->cop0_status |= COP0_STATUS_EXL;
    ctx->pc = selectExceptionVector(ctx, tlbRefill);
    ctx->in_delay_slot = false;
}

std::filesystem::path normalizeAbsolutePath(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }

#if defined(PLATFORM_VITA)
    const std::string generic = path.generic_string();
    const std::size_t colon = generic.find(':');
    if (colon != std::string::npos && colon != 0u) {
        const std::size_t slash = generic.find_first_of("/\\");
        if (slash == std::string::npos || colon < slash) {
            return path.lexically_normal();
        }
    }
#endif

    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        return path.lexically_normal();
    }
    return absolute.lexically_normal();
}

PS2Runtime::IoPaths& runtimeIoPaths() {
    static PS2Runtime::IoPaths paths = []() {
        PS2Runtime::IoPaths defaults;
        std::error_code ec;
        const std::filesystem::path cwd = std::filesystem::current_path(ec);
        defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
        defaults.hostRoot = defaults.elfDirectory;
        defaults.cdRoot = defaults.elfDirectory;
        defaults.mcRoot = defaults.elfDirectory / "mc0";
        return defaults;
    }();

    return paths;
}

std::string readGuestPrintableString(const uint8_t* rdram, uint32_t addr, size_t maxLen) {
    std::string out;
    if (!rdram || maxLen == 0) {
        return out;
    }

    out.reserve(std::min<size_t>(maxLen, 64));
    for (size_t i = 0; i < maxLen; ++i) {
        const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
        if (ch == '\0') {
            break;
        }
        if (ch >= 0x20 && ch < 0x7F) {
            out.push_back(ch);
        } else {
            out.push_back('.');
        }
    }
    return out;
}
} // namespace

static void UploadFrame(Texture2D& tex, PS2Runtime* rt, uint32_t& outWidth, uint32_t& outHeight) {
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static bool s_hasLatchedInitialFrame = false;
    static bool s_completedFrameKey = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static std::vector<uint8_t> s_scratch;

#if !defined(_WIN32)
    std::unique_lock frameLatch(drakan_presentation::g_frameLatchMutex);
#endif
    const auto now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    const auto key = drakan_presentation::g_frameClock.select(rt->eeScheduler().currentVSyncTick(), now);
    const uint64_t currentTick = key.value;
    const bool needsLatch =
        !s_hasLatchedInitialFrame || key.completed != s_completedFrameKey || currentTick != s_lastPresentationTick;
    if (needsLatch) {
#if !defined(_WIN32)
        if (!key.completed) // Completed software flips already own a captured image.
#endif
            rt->gs().latchHostPresentationFrame();
        s_lastPresentationTick = currentTick;
        s_completedFrameKey = key.completed;
        s_hasLatchedInitialFrame = true;
    } else if (s_hasUploadedFrame) {
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        return;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    const bool hasFrame = rt->gs().copyLatchedHostPresentationFrame(s_scratch, width, height, &displayFbp, &sourceFbp,
                                                                    &usedPreferredDisplaySource);
#if !defined(_WIN32)
    frameLatch.unlock(); // Never hold the image/revision lock across GL calls.
#endif
    if (!hasFrame) {
        drakan_presentation::g_frameMetrics.uploadError();
        // No guest frame yet (start-up): show black, not a debug colour box in the middle of the window.
        Image blank = GenImageColor(tex.width, tex.height, BLACK);
        UpdateTexture(tex, blank.data);
        UnloadImage(blank);
        outWidth = tex.width;
        outHeight = tex.height;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        s_hasUploadedFrame = true;
        return;
    }

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u || displayFbp != s_lastDisplayFbp || sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred || width != s_lastWidth || height != s_lastHeight) {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount << " tick=" << currentTick
                      << " displayFbp=" << displayFbp << " sourceFbp=" << sourceFbp << " size=" << width << "x"
                      << height << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    if (!width || !height || width > 8192 || height > 8192 || uint64_t(width) * height * 4 != s_scratch.size()) {
        drakan_presentation::g_frameMetrics.uploadError();
        outWidth = tex.width;
        outHeight = tex.height;
        return;
    }
    if (tex.width != int(width) || tex.height != int(height)) {
        // Match storage to scanout rather than padding/truncating every image
        // to 640x512. The presenter must sample the same dimensions it uploads,
        // and future higher-resolution scanouts must not be clipped here.
        Image image{s_scratch.data(), int(width), int(height), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        auto next = LoadTextureFromImage(image);
        if (!next.id) {
            drakan_presentation::g_frameMetrics.uploadError();
            outWidth = tex.width;
            outHeight = tex.height;
            return;
        }
        SetTextureFilter(next, TEXTURE_FILTER_BILINEAR);
        if (tex.id)
            UnloadTexture(tex);
        tex = next;
    } else
        UpdateTexture(tex, s_scratch.data());
    if (key.completed && drakan_presentation::g_frameMetrics.enabled()) {
        const auto uploadedAt =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        drakan_presentation::g_frameMetrics.uploaded(key.value, uploadedAt);
    }
    s_lastWidth = width;
    s_lastHeight = height;
    outWidth = width;
    outHeight = height;
    s_hasUploadedFrame = true;
}

// Drakan debug: write watch (see ps2TraceGuestWrite). PS2X_WATCH_W=<lo>,<hi>[,<max hits>]
namespace {
struct WatchEnt {
    uint32_t addr, size, ra, sp;
    uint64_t value;
};
WatchEnt g_watchRing[512];
std::atomic<uint32_t> g_watchHead{0};
} // namespace

void ps2WatchWriteHit(uint32_t guestAddr, uint32_t size, uint64_t value, const R5900Context* ctx) {
    static const bool ringMode =
        std::getenv("PS2X_WATCH_RING") != nullptr; // keep the last 512 hits, dumped by ps2WatchFlush()
    if (ringMode) {
        const uint32_t h = g_watchHead++ & 511u;
        g_watchRing[h] = {guestAddr, size, (uint32_t)_mm_extract_epi32(ctx->r[31], 0),
                          (uint32_t)_mm_extract_epi32(ctx->r[29], 0), value};
        return;
    }
    static std::atomic<int> hits{0};
    static const int maxHits = []() {
        const char* e = std::getenv("PS2X_WATCH_W");
        const char* c = e ? std::strrchr(e, ',') : nullptr;
        return (c && c != std::strchr(e, ',')) ? std::atoi(c + 1) : 200;
    }();
    const int n = hits++;
    if (n < maxHits)
        std::fprintf(stderr, "[watch-w #%d] addr=%08x size=%u value=%08x%08x ra=%08x pc=%08x sp=%08x\n", n, guestAddr,
                     size, (uint32_t)(value >> 32), (uint32_t)value, (uint32_t)_mm_extract_epi32(ctx->r[31], 0),
                     ctx->pc, (uint32_t)_mm_extract_epi32(ctx->r[29], 0));
}

void ps2WatchFlush() {
    const uint32_t h = g_watchHead.load();
    const uint32_t n = h < 512 ? h : 512;
    std::fprintf(stderr, "[watch-ring] last %u watched writes (oldest first)\n", n);
    for (uint32_t k = 0; k < n; ++k) {
        const WatchEnt& e = g_watchRing[(h - n + k) & 511u];
        std::fprintf(stderr, "[watch-ring] addr=%08x size=%u value=%08x%08x ra=%08x sp=%08x\n", e.addr, e.size,
                     (uint32_t)(e.value >> 32), (uint32_t)e.value, e.ra, e.sp);
    }
}

PS2Runtime::PS2Runtime() {
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    m_guestHeapBase = kGuestHeapDefaultBase;
    m_guestHeapEnd = kGuestHeapDefaultBase;
    m_guestHeapLimit = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
    m_guestHeapSuggestedBase = kGuestHeapDefaultBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
    m_asyncCallbackStackTop = PS2_RETAIL_RAM_SIZE;
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback, DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback, void* userData) {
    if (m_debugUiInitialized && m_debugUiShutdownCallback) {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime() {
    try {
        requestStop();
        m_gs.shutdownD3D11();
        drakanShutdownHle(*this);
        vu1async::sync();
        vu1batch::unbind(m_memory);
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        if (IsAudioDeviceReady()) {
            CloseAudioDevice();
            m_audioBackend.setAudioReady(false);
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback) {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady()) {
            CloseWindow();
        }

        m_loadedModules.clear();
    } catch (const std::exception& e) {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void* arguments,
                                                      uint32_t argumentSize) {
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void* arguments,
                                                            uint32_t argumentSize) {
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t* result) {
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest& request) const {
    return m_iopSubsystem->selectRpcAbi(request);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept {
    if (m_hleRpcHooks.canBind && m_hleRpcHooks.canBind(sid)) {
        return true;
    }
    return m_iopSubsystem->canBindRpc(sid);
}

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t* rdram, R5900Context* ctx, ps2x::iop::RpcRequest request) {
    if (m_hleRpcHooks.handle) {
        ps2x::iop::RpcResult hle{};
        if (m_hleRpcHooks.handle(*this, rdram, ctx, request, hle)) {
            return hle;
        }
    }
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    return m_iopSubsystem->handleRpc(request);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t* rdram, const ps2x::iop::SifTransfer& transfer) {
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept {
    m_iopSubsystem->runEeCycles(eeCycles);
}

void PS2Runtime::resetIop() {
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const {
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment) {
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address) {
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void* destination, size_t size) const {
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void* source, size_t size) {
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size) {
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const {
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

bool PS2Runtime::syncCoreSubsystems() {
    uint8_t* const rdram = m_memory.getRDRAM();
    uint8_t* const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram) {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram) {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    m_gifArbiter.setProcessPacketFn([this](const uint8_t* data, uint32_t size) { m_gs.processGIFPacket(data, size); });
    m_gifArbiter.setProcessPathPacketFn(
        [this](uint8_t path, const uint8_t* data, uint32_t size) { m_gs.processGIFPacketPath(path, data, size); });
    gif_direct::g_gs = &m_gs; // the same routing for packets that bypass the empty arbiter
    gif_direct::g_arbiter = &m_gifArbiter;
    m_memory.setGifArbiter(&m_gifArbiter);
    m_memory.setLocalToHostFn([this](uint8_t* dst, uint32_t n) { return m_gs.consumeLocalToHostBytes(dst, n); });
    GsCapture::instance().configure(&m_memory.gs());
    m_memory.setVu1MetaProvider([this](bool& dEn, bool& tEn, void*& ctx) {
        R5900Context* cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
        if (!cpuContext)
            cpuContext = &m_cpuContext;
        ctx = cpuContext;
        // PS2X_VU1_CTXCHECK=1: how often is a VIF1 transfer kicked from an invocation context (the storage the VU1
        // worker used to write VPU_STAT into after the invocation had ended)?
        static const bool ctxCheck = std::getenv("PS2X_VU1_CTXCHECK") != nullptr;
        if (ctxCheck) {
            static std::atomic<uint32_t> total{0}, fromInvocation{0};
            const uint32_t t = ++total;
            if (m_eeScheduler && m_eeScheduler->currentContextIsInvocation()) {
                const uint32_t n = ++fromInvocation;
                if (n == 1u || n == 10u || n == 100u || (n % 1000u) == 0u)
                    std::fprintf(stderr, "[vu1ctx] VIF1 kick from an invocation context: %u of %u kicks (tid %d)\n", n,
                                 t, m_eeScheduler->currentThreadId());
            }
        }
        dEn = (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
        tEn = (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
    });
    m_memory.m_debugRaFn = [this]() -> uint32_t {
        R5900Context* c = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
        return c ? getRegU32(c, 31) : 0u;
    };
    m_memory.setVu1MscalCallback([this](uint32_t startPC, uint32_t top, uint32_t itop) {
        R5900Context* cpuContext;
        if (const vu1async::Meta* meta = vu1async::currentMeta()) {
            // running on the VU1 worker: the EE thread's context as captured when the transfer was kicked
            cpuContext = static_cast<R5900Context*>(meta->ctx);
            m_vu1.state().dBitEnabled = meta->dEn;
            m_vu1.state().tBitEnabled = meta->tEn;
        } else {
            cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!cpuContext) {
                cpuContext = &m_cpuContext;
            }
            m_vu1.state().dBitEnabled = (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
            m_vu1.state().tBitEnabled = (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
        }
        const uint64_t vuCyclesBefore = m_vu1.totalCycles();
        if (vu1check::recording())
            vu1check::record(false, startPC, top, itop, m_vu1.state().dBitEnabled, m_vu1.state().tBitEnabled, m_vu1,
                             m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE);
        // The vertex path (vu/ps2_vu1_gpu_live.h): one flag test under the player's `cpu`.
        const auto vertexRun = [&] {
            return vu1gpu::live::Run{
                false, startPC, top, itop, m_vu1, m_memory.getVU1Code(), m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                m_gs,  m_memory};
        };
        const vu1gpu::live::Before vertexPath =
            gsr::vpath::vuAttention() ? vu1gpu::live::beforeRun(vertexRun()) : vu1gpu::live::Before::Execute;
        if (vertexPath == vu1gpu::live::Before::Skipped) {
            // never for an MSCAL today: the set-up stages always execute
        } else if (vu1check::enabled())
            vu1check::run(false, m_vu1, m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(),
                          PS2_VU1_DATA_SIZE, m_gs, &m_memory, startPC, top, itop, 65536);
        else
            m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE, m_gs,
                          &m_memory, startPC, top, itop, 65536);
        if (vertexPath == vu1gpu::live::Before::Shadow)
            vu1gpu::live::afterRun(vertexRun());
        ps2perf::g_vu1Cycles.fetch_add(m_vu1.totalCycles() - vuCyclesBefore, std::memory_order_relaxed);
        ps2perf::g_vu1Runs.fetch_add(1, std::memory_order_relaxed);
        m_vu1VpuStatBits.store((m_vu1.state().stoppedByD ? 0x0200u : 0u) | (m_vu1.state().stoppedByT ? 0x0400u : 0u),
                               std::memory_order_relaxed);
    });
    m_memory.setVu1MscntCallback([this](uint32_t top, uint32_t itop) {
        R5900Context* cpuContext;
        if (const vu1async::Meta* meta = vu1async::currentMeta()) {
            // running on the VU1 worker: the EE thread's context as captured when the transfer was kicked
            cpuContext = static_cast<R5900Context*>(meta->ctx);
            m_vu1.state().dBitEnabled = meta->dEn;
            m_vu1.state().tBitEnabled = meta->tEn;
        } else {
            cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!cpuContext) {
                cpuContext = &m_cpuContext;
            }
            m_vu1.state().dBitEnabled = (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
            m_vu1.state().tBitEnabled = (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
        }
        const uint64_t vuCyclesBefore = m_vu1.totalCycles();
        if (vu1check::recording())
            vu1check::record(true, 0, top, itop, m_vu1.state().dBitEnabled, m_vu1.state().tBitEnabled, m_vu1,
                             m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE);
        const auto vertexRun = [&] {
            return vu1gpu::live::Run{
                true, 0,       top, itop, m_vu1, m_memory.getVU1Code(), m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                m_gs, m_memory};
        };
        const vu1gpu::live::Before vertexPath =
            gsr::vpath::vuAttention() ? vu1gpu::live::beforeRun(vertexRun()) : vu1gpu::live::Before::Execute;
        if (vertexPath == vu1gpu::live::Before::Skipped) {
            // the run left the microprogram: a strip stage or a batch run (vu/ps2_vu1_gpu_live.h)
        } else if (vu1check::enabled())
            vu1check::run(true, m_vu1, m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(),
                          PS2_VU1_DATA_SIZE, m_gs, &m_memory, 0, top, itop, 65536);
        else
            m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE, m_memory.getVU1Data(), PS2_VU1_DATA_SIZE, m_gs,
                         &m_memory, top, itop, 65536);
        if (vertexPath == vu1gpu::live::Before::Shadow)
            vu1gpu::live::afterRun(vertexRun());
        ps2perf::g_vu1Cycles.fetch_add(m_vu1.totalCycles() - vuCyclesBefore, std::memory_order_relaxed);
        ps2perf::g_vu1Runs.fetch_add(1, std::memory_order_relaxed);
        m_vu1VpuStatBits.store((m_vu1.state().stoppedByD ? 0x0200u : 0u) | (m_vu1.state().stoppedByT ? 0x0400u : 0u),
                               std::memory_order_relaxed);
    });
    vu1batch::bind(m_memory, m_vu1, [this](uint64_t cycles, uint64_t runs, uint64_t pairs) {
        ps2perf::g_vu1Cycles.fetch_add(cycles, std::memory_order_relaxed);
        ps2perf::g_vu1Runs.fetch_add(runs, std::memory_order_relaxed);
        ps2perf::g_vu1Pairs.fetch_add(pairs, std::memory_order_relaxed);
        m_vu1VpuStatBits.store((m_vu1.state().stoppedByD ? 0x0200u : 0u) | (m_vu1.state().stoppedByT ? 0x0400u : 0u),
                               std::memory_order_relaxed);
    });
    if (vu1check::benchRequested())
        vu1check::bench(m_memory, m_gs);
    resetIop();
    m_vu0.reset();
    m_vu1.reset();
    m_vu1VpuStatBits.store(0u, std::memory_order_relaxed);

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char* title) {
    if (const char* w = std::getenv("PS2X_WATCH_W")) {
        unsigned lo = 0, hi = 0;
        if (std::sscanf(w, "%x,%x", &lo, &hi) == 2) {
            g_ps2WatchLo = lo;
            g_ps2WatchHi = hi;
        }
    }

    try {
        if (!m_memory.initialize()) {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

        if (const char* pw = std::getenv(
                "PS2X_WATCH_POLL")) // Drakan debug: report changes of one guest word (any writer, incl. HLE/DMA)
        {
            unsigned pa = 0;
            if (std::sscanf(pw, "%x", &pa) == 1) {
                uint8_t* ram = m_memory.getRDRAM();
                std::thread([ram, pa]() {
                    uint32_t last = 0;
                    std::memcpy(&last, ram + pa, 4);
                    const auto t0 = std::chrono::steady_clock::now();
                    for (;;) {
                        uint32_t v = 0;
                        std::memcpy(&v, ram + pa, 4);
                        if (v != last) {
                            std::fprintf(stderr, "[watch-poll] t=%.3f [%08x] %08x -> %08x\n",
                                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(),
                                         pa, last, v);
                            last = v;
                        }
                        std::this_thread::sleep_for(std::chrono::microseconds(100));
                    }
                }).detach();
            }
        }

        if (!syncCoreSubsystems()) {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
#if defined(PLATFORM_VITA)
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
#else
#if defined(PS2X_HAVE_GSR) && defined(__ANDROID__)
        const auto renderer = drakan_cfg::getString("video", "renderer", "PS2X_GS", "vulkan");
        if (renderer == "sw" || renderer == "software" || renderer == "cpu") {
            InitWindow(0, 0, title);
            drakanAndroidInstallTouch(GetScreenWidth(), GetScreenHeight());
            SetExitKey(0);
            SetTargetFPS(60);
        } else {
            drakan_settings_host::setPortableRuntime(*this);
            if (!drakan_win::create(title, 0, 0))
                return false;
            m_nativeWindow = true;
            if (!m_gs.enableD3D11(drakan_win::handle())) {
                std::cerr << "[gs] Android Vulkan renderer failed to start" << std::endl;
                drakan_win::destroy();
                m_nativeWindow = false;
                return false;
            }
            std::cerr << "[gs] backend: gsr (Android Vulkan)" << std::endl;
        }
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#elif defined(PS2X_HAVE_GSR)
        // Drakan: settings come from drakan.ini (created with defaults on first run); the GS renderer (D3D11 or WebGPU
        // on Windows, WebGPU on Linux) is the default.
        drakan_cfg::enableDpiAwareness();
        std::string rendererPref = drakan_cfg::getString("video", "renderer", "PS2X_GS", "webgpu");
        for (char& c : rendererPref)
            c = (char)std::tolower((unsigned char)c);
        const bool wantD3D11 = !(rendererPref == "sw" || rendererPref == "software" || rendererPref == "cpu");
        const int hostW = wantD3D11
                              ? std::max(320, drakan_cfg::getInt("video", "window_width", "DRAKAN_WINDOW_WIDTH", 1280))
                              : HOST_WINDOW_WIDTH;
        const int hostH = wantD3D11
                              ? std::max(240, drakan_cfg::getInt("video", "window_height", "DRAKAN_WINDOW_HEIGHT", 960))
                              : HOST_WINDOW_HEIGHT;
        // raylib / GLFW OpenGL window: only the software GS reference path (and the fallback below) uses it
        auto initRaylibWindow = [&]() {
            SetConfigFlags(FLAG_WINDOW_RESIZABLE);
            InitWindow(hostW, hostH, title);
            SetTargetFPS(60);
            // raylib's PollInputEvents() otherwise blocks (glfwWaitEvents) for as long as the window is minimised,
            // which stops the host loop (presents, overlay, pause logic). The guest must keep its own pace regardless
            // of the window state.
            SetWindowState(FLAG_WINDOW_ALWAYS_RUN);
        };
        // The GS renderer gets the native game window (drakan_window.cpp: Win32, drakan_window_glfw.cpp: GLFW without
        // a client API) with its swapchain / surface on it, so driver overlays (NVIDIA / AMD / Steam / capture) hook an
        // ordinary game window. raylib is then only used for audio output.
        m_nativeWindow = wantD3D11 && drakan_win::create(title, hostW, hostH);
        if (wantD3D11 && !m_nativeWindow)
            std::cerr << "[gs] native window creation failed, using the raylib window" << std::endl;
        if (!m_nativeWindow)
            initRaylibWindow();
#if !defined(__EMSCRIPTEN__) // the browser's audio is the page's AudioWorklet
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#endif
        {
            if (wantD3D11) {
                if (m_gs.enableD3D11(m_nativeWindow ? drakan_win::handle() : GetWindowHandle())) {
                    // The API in use is on the "[gsr] <API> renderer on '<adapter>'" line.
                    std::cerr << "[gs] backend: gsr (GPU renderer)" << std::endl;
                    if (m_nativeWindow)
                        drakan_win::show(); // after the renderer applied the start-up window mode
                } else {
                    std::cerr << "[gs] d3d11 backend failed to start, falling back to the software GS" << std::endl;
                    if (m_nativeWindow) {
                        drakan_win::destroy();
                        m_nativeWindow = false;
                        initRaylibWindow();
                    }
                }
            } else {
                std::cerr << "[gs] backend: software" << std::endl;
            }
        }
#else
        SetConfigFlags(FLAG_WINDOW_RESIZABLE);
#if defined(__ANDROID__)
        // Use the native surface so the game frame, touch controls and Android touch coordinates share a viewport.
        InitWindow(0, 0, title);
        drakanAndroidInstallTouch(GetScreenWidth(), GetScreenHeight());
#else
        InitWindow(std::max(320, drakan_cfg::getInt("video", "window_width", "DRAKAN_WINDOW_WIDTH", 960)),
                   std::max(240, drakan_cfg::getInt("video", "window_height", "DRAKAN_WINDOW_HEIGHT", 720)), title);
#endif
        SetExitKey(0); // Escape is a guest control, not a host quit shortcut.
#if !defined(__EMSCRIPTEN__)
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#endif
        // Poll completed software frames more often than the guest's 30 Hz
        // budget. A 60 Hz host limiter can skip a finished image while its
        // successor is being rendered; this does not change the guest clock.
        const char* presentFps = std::getenv("DRAKAN_SOFTWARE_PRESENT_FPS");
#if defined(__ANDROID__)
        constexpr int defaultPresentFps = 60;
#else
        constexpr int defaultPresentFps = 120;
#endif
        SetTargetFPS(presentFps ? std::clamp(std::atoi(presentFps), 30, 240) : defaultPresentFps);
#endif
#endif
        if (m_debugUiInitCallback && !m_nativeWindow) // the debug panel (rlImGui) needs raylib's OpenGL window
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    } catch (const std::exception& e) {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

bool PS2Runtime::loadELF(const std::string& elfPath) {
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file) {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader))) {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header))) {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC) {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u) {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC) {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader)) {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize)) {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++) {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) + static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize)) {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char*>(&ph), sizeof(ph))) {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u) {
            continue;
        }

        if (ph.filesz > ph.memsz) {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize)) {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch = ph.vaddr >= PS2_SCRATCHPAD_BASE && ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try {
            physAddr = m_memory.translateAddress(ph.vaddr);
        } catch (const std::exception& e) {
            std::cerr << "Failed to translate ELF segment " << i << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize =
            scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE) : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize) {
            std::cerr << "ELF segment " << i << " exceeds " << (scratch ? "scratchpad" : "RDRAM") << " bounds (vaddr=0x"
                      << std::hex << ph.vaddr << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t* destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase) {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t* dest = destBase + physAddr;
        if (ph.filesz > 0u) {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char*>(dest), ph.filesz)) {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz) {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr << " - 0x"
                                          << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz << ", memsz: 0x" << ph.memsz << ")" << std::dec
                                          << std::endl);

        if (!scratch) {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max()) {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd = (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                                               ? std::numeric_limits<uint32_t>::max()
                                               : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment) {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RETAIL_RAM_SIZE) {
        maxLoadedRdramEnd = PS2_RETAIL_RAM_SIZE;
    }

    const uint32_t paddedEnd = (maxLoadedRdramEnd > (PS2_RETAIL_RAM_SIZE - kGuestHeapSafetyPad))
                                   ? PS2_RETAIL_RAM_SIZE
                                   : (maxLoadedRdramEnd + kGuestHeapSafetyPad);
    const uint32_t suggestedHeapBase = alignGuestHeapValue(paddedEnd, kGuestHeapDefaultAlignment);
    {
        std::lock_guard<std::mutex> lock(m_guestHeapMutex);
        if (!m_guestHeapConfigured) {
            const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);
            m_guestHeapBase = m_guestHeapSuggestedBase;
            m_guestHeapEnd = m_guestHeapSuggestedBase;
            m_guestHeapLimit = hardLimit;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
        m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RETAIL_RAM_SIZE);
        m_asyncCallbackStackTop = PS2_RETAIL_RAM_SIZE;
    }

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid) {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError)) {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this, elfPath, m_cpuContext.pc, elfCrc32, elfCrc32Valid);

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths& PS2Runtime::getIoPaths() {
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths& paths) {
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty()) {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty()) {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty()) {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty()) {
        normalized.mcRoot = normalized.elfDirectory / "mc0";
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string& elfPath) {
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty()) {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty()) {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        paths.mcRoot = paths.elfDirectory / "mc0";
    }
    // The extracted ELF lives in the disposable build folder (drakan.ini `elf`). The cards belong to the play folder,
    // the folder of the executable, whatever the working directory or the ELF's place (drakan_card_root.h, issue #6).
    // Platforms where exeDir() is only the launch directory keep the card next to the ELF.
#if defined(_WIN32) || (defined(__linux__) && !defined(__EMSCRIPTEN__))
    const std::string playDir = drakan_cfg::exeDir();
#else
    const std::string playDir;
#endif
    // DRAKAN_MEMCARD_DIR=<dir>: memory card 1 root (card 2 is the sibling "mc1" or "<dir>_slot1"); test runs point it
    // at an empty scratch folder to boot without saves and never touch the player's cards.
    const char* mc = std::getenv("DRAKAN_MEMCARD_DIR");
    if (std::filesystem::path root = drakan_card_root::resolve(mc, playDir, paths.elfDirectory); !root.empty()) {
        paths.mcRoot = std::move(root);
    }
#if defined(_WIN32)
    // Windows builds up to v0.1.11 saved next to the ELF (native Linux never did): bring the saves the play folder
    // lacks over (a copy, nothing is replaced or removed). The builder's migrate_saves.py settles saves that both
    // places have. A failure here only leaves the old saves where they are; it must never stop the boot.
    if (!(mc && *mc) && !playDir.empty()) {
        try {
            for (const auto& save : drakan_card_root::adoptMissingSaves(paths.elfDirectory, playDir)) {
                const std::u8string from = save.from.u8string(), to = save.to.u8string();
                std::fprintf(stderr, "[mc] copied the save '%s' into the play folder: '%s'\n",
                             reinterpret_cast<const char*>(from.c_str()), reinterpret_cast<const char*>(to.c_str()));
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[mc] the saves next to the ELF were not copied: %s\n", error.what());
        }
    }
#endif

    setIoPaths(paths);
}

namespace {
bool generatedFunctionTableSlot(uint32_t address, uint32_t& slot) {
    if ((address & 3u) != 0u || g_ps2RecompiledFunctionTableSlotCount == 0u) {
        return false;
    }

    if (address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd) {
        return false;
    }

    const uint32_t offset = address - g_ps2RecompiledFunctionTableBase;
    slot = offset >> 2;
    return slot < g_ps2RecompiledFunctionTableSlotCount;
}
} // namespace

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func) {
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot)) {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << g_ps2RecompiledFunctionTableBase << ", 0x"
                  << g_ps2RecompiledFunctionTableEnd << ")" << std::dec << std::endl;
        return false;
    }

    g_ps2RecompiledFunctionTable[slot] = func;
    return true;
}

uint32_t PS2Runtime::readEeCount(R5900Context* ctx) {
    static const auto start = std::chrono::steady_clock::now();
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
    // 294.912 MHz = 0.294912 cycles per ns; cop0_count holds the guest-written offset
    return static_cast<uint32_t>(static_cast<uint64_t>(ns) * 294912ull / 1000000ull) + ctx->cop0_count;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func) {
    return replaceFunction(address, func);
}

bool PS2Runtime::hasFunction(uint32_t address) const {
    uint32_t slot = 0u;
    return generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr;
}

const char* describeGuestBranchKind(PS2Runtime::GuestBranchKind kind) {
    switch (kind) {
        case PS2Runtime::GuestBranchKind::DirectJump:
            return "DirectJump";
        case PS2Runtime::GuestBranchKind::DirectCall:
            return "DirectCall";
        case PS2Runtime::GuestBranchKind::IndirectJump:
            return "IndirectJump";
        case PS2Runtime::GuestBranchKind::IndirectCall:
            return "IndirectCall";
        case PS2Runtime::GuestBranchKind::Return:
            return "Return";
        default:
            return "Unknown";
    }
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address) {
    pushDispatchPc(address);

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot)) {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr) {
            return fn;
        }
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address << " tableBase=0x"
              << g_ps2RecompiledFunctionTableBase << " tableEnd=0x" << g_ps2RecompiledFunctionTableEnd
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory() << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram, ctx, badPc, 0u, PS2Runtime::GuestBranchKind::IndirectJump, "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy) {
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const {
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce() {
    m_missingFunctionReported.store(false, std::memory_order_release);
    m_missingFunctionUnrecovered.store(false, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t* rdram, R5900Context* ctx, uint32_t targetPc, uint32_t sourcePc,
                                       GuestBranchKind kind, const char* debugName) {
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    const bool firstReport = !m_missingFunctionReported.exchange(true, std::memory_order_acq_rel);

    const uint32_t pc = ctx->pc;
    const uint32_t ra = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0));
    const uint32_t sp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0));
    const uint32_t gp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0));
    const uint32_t a0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0));
    const uint32_t a1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0));
    const uint32_t a2 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0));
    const uint32_t a3 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0));
    const uint32_t s0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0));
    const uint32_t s1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0));
    const uint32_t v0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0));
    const uint32_t v1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0));

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t& out) -> bool {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t)) {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t& out) -> bool {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base) {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable = readGuestU32Offset(a0, 0x00u, a0Word0) && readGuestU32Offset(a0, 0x04u, a0Word4) &&
                            readGuestU32Offset(a0, 0x08u, a0Word8) && readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable = readGuestU32Offset(s0, 0x00u, s0Word0) && readGuestU32Offset(s0, 0x04u, s0Word4) &&
                            readGuestU32Offset(s0, 0x08u, s0Word8) && readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable = s0Readable && s0Word4 != 0u && readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
                                readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
                                readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
                                readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable = a0Readable && a0Word0 != 0u && readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
                                readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
                                readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
                                readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    // Return addresses found on the guest stack (a word w with a jal / jalr at w-8): the caller chain of a
    // null call, which the dispatch history alone does not give (docs/journal/2026-11-02/ootf-null-controller.md).
    std::string stackRas;
    if (rdram && sp >= 0x1000u && sp < PS2_RAM_SIZE - 0x1000u) {
        int found = 0;
        for (uint32_t off = 0; off < 0x800u && found < 14; off += 4u) {
            uint32_t w = 0u, ins = 0u;
            if (!readGuestU32At(sp + off, w) || w < 0x100008u || w >= 0x4f0000u || (w & 3u) != 0u ||
                !readGuestU32At(w - 8u, ins))
                continue;
            if ((ins >> 26) == 3u || ((ins >> 26) == 0u && (ins & 0x3fu) == 9u)) {
                char buf[32];
                std::snprintf(buf, sizeof buf, " +%x:%x", static_cast<unsigned>(off), static_cast<unsigned>(w));
                stackRas += buf;
                ++found;
            }
        }
    }

    // 0x10822c is the owner call of 0x108208(controller). Its callers 0x103928 <- 0x109058 <- 0x140ba8 walk the scene's
    // object list (scene+0x488 pointers, count at +0x490) calling 0x109058(object->controller at +0x50); a null
    // controller ends here. 0x109058 saved the walker's s0 (the object), s1 (its index) and s2 (the scene) at
    // sp+0xa0 / +0xb0 / +0xc0 of this frame.
    std::string nullObject;
    if (rdram && sourcePc == 0x10822cu && sp >= 0x1000u && sp < PS2_RAM_SIZE - 0x1000u) {
        uint32_t obj = 0u, idx = 0u, scene = 0u;
        readGuestU32At(sp + 0xa0u, obj);
        readGuestU32At(sp + 0xb0u, idx);
        readGuestU32At(sp + 0xc0u, scene);
        std::ostringstream o;
        o << " walker-object=0x" << std::hex << obj << " index=0x" << idx << " scene=0x" << scene << " object-words:";
        for (uint32_t off = 0; off < 0x120u && obj != 0u; off += 4u) {
            uint32_t w = 0u;
            if (readGuestU32At(obj + off, w) && w != 0u)
                o << " +" << off << "=" << w;
        }
        uint32_t arr = 0u, cnt = 0u;
        readGuestU32At(scene + 0x488u, arr);
        readGuestU32At(scene + 0x490u, cnt);
        o << " | scene-list n=" << std::dec << cnt << std::hex << " [object:+4,+8,ctrl(+50),+70]";
        for (uint32_t i = 0; i < cnt && i < 64u && arr != 0u; ++i) {
            uint32_t e = 0u, f4 = 0u, f8 = 0u, c = 0u, f70 = 0u;
            readGuestU32At(arr + i * 4u, e);
            readGuestU32At(e + 4u, f4);
            readGuestU32At(e + 8u, f8);
            readGuestU32At(e + 0x50u, c);
            readGuestU32At(e + 0x70u, f70);
            o << " [" << e << ":" << f4 << "," << f8 << "," << c << "," << f70 << "]";
        }
        nullObject = o.str();
    }

    if (firstReport) {
        std::ostringstream oss;
        uint32_t lpc_ = 0, lra_ = 0, lsp_ = 0;
        int ltid_ = 0;
        if (m_eeScheduler)
            m_eeScheduler->sampleLive(lpc_, lra_, lsp_, ltid_);
        oss << "[guest-branch:missing-target] tid=" << std::dec << ltid_ << " kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>") << " source=0x" << std::hex << sourcePc << " target=0x"
            << targetPc << " pc=0x" << pc << " ra=0x" << ra << " sp=0x" << sp << " gp=0x" << gp << " a0=0x" << a0
            << " a1=0x" << a1 << " a2=0x" << a2 << " a3=0x" << a3 << " s0=0x" << s0 << " s1=0x" << s1 << " v0=0x" << v0
            << " v1=0x" << v1 << " a0Readable=" << (a0Readable ? "yes" : "no") << " a0[0]=0x" << a0Word0 << " a0[4]=0x"
            << a0Word4 << " a0[8]=0x" << a0Word8 << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no") << " s0[0]=0x" << s0Word0 << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8 << " s0[c]=0x" << s0WordC << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0 << " record[4]=0x" << recordWord4 << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC << " vtableReadable=" << (vtableReadable ? "yes" : "no") << " vtbl[0]=0x"
            << vtableSlot0 << " vtbl[4]=0x" << vtableSlot4 << " vtbl[8]=0x" << vtableSlot8 << " vtbl[c]=0x"
            << vtableSlotC << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy) << " stack-ras=" << stackRas << nullObject
            << " trace=" << formatDispatchHistory() << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
        }
    }

    if (!firstReport) {
        // Later reports in one line each (a recovered first call can be followed by one that ends the thread).
        static std::atomic<uint32_t> s_laterReports{0};
        if (s_laterReports.fetch_add(1) < 16)
            std::fprintf(stderr,
                         "[guest-branch:missing-target] (again) kind=%s source=0x%x target=0x%x ra=0x%x a0=0x%x "
                         "s1=0x%x stack-ras=%s\n",
                         describeGuestBranchKind(kind), sourcePc, targetPc, ra, a0, s1, stackRas.c_str());
    }

    if (firstReport && policy == MissingFunctionPolicy::BreakOnce) {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx) {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop) {
        requestStop();
    }
}

namespace {
// Drakan diagnostics: PS2X_TRACE_RING=1 keeps the last 512 guest control transfers; ps2TraceRingFlush() prints them
// (called when the main thread exits, to see why the game ended).
struct RingEnt {
    uint32_t src, dst, ra, a0;
    uint8_t kind;
    int16_t tid;
    uint32_t seq;
};
RingEnt g_traceRing[512];
std::atomic<uint32_t> g_traceRingHead{0};
const long g_dispatchTraceMax = []() {
    const char* e = std::getenv("PS2X_TRACE_CALLS");
    return e ? std::atol(e) : 0L;
}();
const bool g_ringOn = std::getenv("PS2X_TRACE_RING") != nullptr;
} // namespace
namespace {
// PS2X_TRACE_PCS=hex,hex,...: log every guest call/jump whose target is one of the listed addresses (thread id, a0-a3,
// ra).
const std::vector<uint32_t> g_tracePcs = []() {
    std::vector<uint32_t> v;
    if (const char* e = std::getenv("PS2X_TRACE_PCS")) {
        const char* p = e;
        while (*p) {
            char* end = nullptr;
            const unsigned long x = std::strtoul(p, &end, 16);
            if (end == p)
                break;
            v.push_back(static_cast<uint32_t>(x));
            if (*end != ',')
                break;
            p = end + 1;
        }
    }
    return v;
}();
} // namespace
bool g_ps2DispatchTrace = g_dispatchTraceMax > 0 || g_ringOn || !g_tracePcs.empty();

std::string ps2FormatDispatchHistoryForCrash() {
    return formatDispatchHistory();
}

void ps2TraceRingFlush(const char* why) {
    const uint32_t h = g_traceRingHead.load();
    const uint32_t n = h < 512u ? h : 512u;
    std::fprintf(stderr, "[trace-ring] %s: last %u control transfers (oldest first)\n", why, n);
    for (uint32_t k = 0; k < n; ++k) {
        const RingEnt& e = g_traceRing[(h - n + k) & 511u];
        std::fprintf(stderr, "[trace-ring] #%u tid=%d kind=%u 0x%x -> 0x%x ra=0x%x a0=0x%x\n", e.seq, (int)e.tid,
                     e.kind, e.src, e.dst, e.ra, e.a0);
    }
}

void PS2Runtime::traceTransfer(R5900Context* ctx, GuestBranchKind kind, uint32_t sourcePc, uint32_t targetPc) {
    if (g_ringOn) {
        const uint32_t i = g_traceRingHead++ & 511u;
        uint32_t lpc = 0, lra = 0, lsp = 0;
        int ltid = 0;
        if (m_eeScheduler)
            m_eeScheduler->sampleLive(lpc, lra, lsp, ltid);
        g_traceRing[i] = {sourcePc,
                          targetPc,
                          getRegU32(ctx, 31),
                          getRegU32(ctx, 4),
                          static_cast<uint8_t>(kind),
                          static_cast<int16_t>(ltid),
                          g_traceRingHead.load() - 1u};
    }
    if (!g_tracePcs.empty()) {
        for (uint32_t t : g_tracePcs)
            if (t == targetPc) {
                uint32_t lpc = 0, lra = 0, lsp = 0;
                int tid = -1;
                m_eeScheduler->sampleLive(lpc, lra, lsp, tid);
                static std::atomic<uint32_t> seq{0};
                static const auto t0 = std::chrono::steady_clock::now();
                std::fprintf(stderr,
                             "[pc-trace #%u t=%.3f] tid=%d pc=0x%x from=0x%x a0=0x%x a1=0x%x a2=0x%x a3=0x%x ra=0x%x\n",
                             seq++, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), tid,
                             targetPc, sourcePc, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6),
                             getRegU32(ctx, 7), getRegU32(ctx, 31));
                break;
            }
    }
    if (g_dispatchTraceMax <= 0)
        return;
    // Drakan diagnostics: PS2X_TRACE_CALLS=<max lines> logs guest control transfers (call/jump) in order.
    static std::atomic<long> traceCount{0};
    // PS2X_TRACE_FROM=<seconds>: only start tracing after that much wall time (to look at late behaviour)
    static const double traceFrom = []() {
        const char* e = std::getenv("PS2X_TRACE_FROM");
        return e ? std::atof(e) : 0.0;
    }();
    static const auto traceT0 = std::chrono::steady_clock::now();
    if (traceCount.load(std::memory_order_relaxed) < g_dispatchTraceMax &&
        (traceFrom <= 0.0 ||
         std::chrono::duration<double>(std::chrono::steady_clock::now() - traceT0).count() >= traceFrom)) {
        const long n = traceCount.fetch_add(1, std::memory_order_relaxed);
        if (n < g_dispatchTraceMax)
            std::fprintf(stderr, "[trace %ld] %s 0x%x -> 0x%x (ra=0x%x a0=0x%x)\n", n, describeGuestBranchKind(kind),
                         sourcePc, targetPc, getRegU32(ctx, 31), getRegU32(ctx, 4));
    }
}

extern bool g_ps2Unwinding; // EeScheduler.cpp
bool PS2Runtime::dispatchGuestBranch(uint8_t* rdram, R5900Context* ctx, uint32_t targetPc, uint32_t sourcePc,
                                     uint32_t fallthroughPc, GuestBranchKind kind, const char* debugName) {
    ctx->pc = targetPc;
    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);
    if (g_ps2DispatchTrace)
        traceTransfer(ctx, kind, sourcePc, targetPc);

    // Every inter-function transfer is also a deterministic EE safe point.
    // Backward edges inside generated functions use cpTick(), while
    // this charge bounds straight-line call chains that have no local loop.
    if (cpTick(EeScheduler::kGuestDispatchCycles)) {
        return false;
    }

    if (!isCall) {
        if (!hasFunction(targetPc)) {
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
            ctx->pc = targetPc;
            return false;
        }

        ctx->pc = targetPc;
        if (kind != GuestBranchKind::Return) {
            // Tail call: run the target as a nested host call (it returns through the guest $ra, which
            // the caller's own caller expects). Avoids unwinding the host stack on every tail jump.
            RecompiledFunction tailFn = lookupFunction(targetPc);
            tailFn(rdram, ctx, this);
        }
        return false;
    }

    if (!hasFunction(targetPc)) {
        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        // A known null call (resource not resident): skip it instead of ending the thread. identityAddresses builds
        // only: the call site is a PAL address.
        if (kind == GuestBranchKind::IndirectCall && drakan_region::build().identityAddresses &&
            drakan_null_call_recovery::shouldSkip(true, targetPc, sourcePc)) {
            static std::atomic<uint32_t> skipped{0};
            const uint32_t n = skipped.fetch_add(1) + 1;
            if (n <= 3 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                             "[recovered] call through a null vtable slot at 0x%x skipped: the object behind the "
                             "handle is missing (%u so far)\n",
                             sourcePc, n);
            ctx->pc = fallthroughPc;
            return true;
        }

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall) {
            ctx->pc = fallthroughPc;
            return true;
        }

        // Nothing recovered or skipped it: this target ends the calling thread (EeScheduler reads the flag at pc 0).
        m_missingFunctionUnrecovered.store(true, std::memory_order_release);

        if (policy == MissingFunctionPolicy::ContinueToTarget) {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            return false;
        }

        return false;
    }

    RecompiledFunction targetFn = lookupFunction(targetPc);
    const uint32_t entryPc = ctx->pc;
    targetFn(rdram, ctx, this);

    if (isStopRequested() || ctx->pc == 0u) {
        return false;
    }

    if (ctx->pc == entryPc) {
        // A callee that leaves pc untouched is either a runtime stub that "returned" or a recompiled function that was
        // unwound by a checkpoint at a back-edge to its own entry (35 functions of the Drakan ELF loop to their first
        // instruction: list walks, tail recursion, spin loops). The latter must be resumed later, NOT treated as
        // completed: the caller would continue with the callee's half-computed registers (wrong search result, skipped
        // wait, ...) while the scheduler preempts the thread anyway. PS2X_UNWIND_FIX=0 restores the old behaviour (A/B
        // tests) and reports the first occurrences.
        static const bool fixOn = !(std::getenv("PS2X_UNWIND_FIX") && std::getenv("PS2X_UNWIND_FIX")[0] == '0');
        if (g_ps2Unwinding) {
            if (fixOn) {
                return false;
            }
            static std::atomic<int> reported{0};
            if (reported.fetch_add(1) < 20)
                std::fprintf(stderr,
                             "[unwind-at-entry] callee 0x%x was unwound at its own entry (call from 0x%x) and is "
                             "treated as returned (PS2X_UNWIND_FIX=0)\n",
                             targetPc, sourcePc);
        }
        ctx->pc = fallthroughPc;
    }

    return ctx->pc == fallthroughPc;
}

void PS2Runtime::SignalException(R5900Context* ctx, PS2Exception exception) {
    if (exception == EXCEPTION_INTEGER_OVERFLOW) {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception), exception == EXCEPTION_TLB_REFILL);
}

void PS2Runtime::executeVU0Microprogram(uint8_t* rdram, R5900Context* ctx, uint32_t address) {
    (void)rdram;

    uint8_t* const vu0Code = m_memory.getVU0Code();
    uint8_t* const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE) {
        seedVu0IdleSuccess(ctx);
        return;
    }

    m_vu0.reset();
    copyVu0ContextToState(ctx, m_vu0.state());
    m_vu0.execute(vu0Code, PS2_VU0_CODE_SIZE, vu0Data, PS2_VU0_DATA_SIZE, m_gs, &m_memory, startPC, 0u, ctx->vu0_itop,
                  4096);
    copyVu0StateToContext(m_vu0.state(), ctx);
}

void PS2Runtime::vu0StartMicroProgram(uint8_t* rdram, R5900Context* ctx, uint32_t address) {
    // VCALLMS and VCALLMSR both route here.
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::handleSyscall(uint8_t* rdram, R5900Context* ctx) {
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t* rdram, R5900Context* ctx, uint32_t encodedSyscallId) {
    if (ctx->in_delay_slot) {
        throw std::runtime_error(
            "Attempted to execute a syscall inside a branch delay slot! "
            "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId =
        (encodedSyscallId != 0u) ? encodedSyscallId : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this)) {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t* rdram, R5900Context* ctx) {
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t* rdram) {
    if (!m_memory.hasCompletedDmacCauses()) // runs after every store outside main RAM; almost always empty
        return;
    for (uint32_t cause : m_memory.consumeCompletedDmacCauses()) {
        ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
    }
}

void PS2Runtime::handleTrap(uint8_t* rdram, R5900Context* ctx) {
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t* rdram, R5900Context* ctx) {
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid)) {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) | ((pfn & 0x000FFFFFu) << 6) | (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t* rdram, R5900Context* ctx) {
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid)) {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t* rdram, R5900Context* ctx) {
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0) {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired) {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid)) {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t* rdram, R5900Context* ctx) {
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0) {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) | (static_cast<uint32_t>(index) & 0x3Fu);
    } else {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context* ctx) {
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment) {
    if (alignment == 0) {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask)) {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment) {
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment) {
    if (!isGuestHeapAlignmentValid(alignment)) {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const {
    uint32_t normalized = guestBase;
    if (normalized >= PS2_RETAIL_RAM_SIZE) {
        normalized &= PS2_RETAIL_RAM_SIZE - 1u;
    }
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
    return std::min(normalized, hardLimit);
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const {
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RETAIL_RAM_SIZE);
    if (guestLimit == 0u || guestLimit > hardLimit) {
        return hardLimit;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit) {
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u) {
        const uint32_t fallbackBase =
            (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base) {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base) {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base) {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked() {
    if (m_guestHeapConfigured) {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kGuestHeapDefaultBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const {
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i) {
        const GuestHeapBlock& block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment) {
    if (size == 0u) {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u))) {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u) {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i) {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free) {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr) {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd) {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd) {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u) {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u) {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i), replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked() {
    if (m_guestHeapBlocks.empty()) {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size()) {
        GuestHeapBlock& prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock& curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr) {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr) {
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0) {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit) {
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u) {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment) {
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment) {
    if (count == 0u || size == 0u) {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size)) {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u) {
        if (uint8_t* block = resolveGuestSpan(m_memory.getRDRAM(), guestAddr, totalSize))
            std::memset(block, 0, totalSize);
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment) {
    if (guestAddr == 0u) {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u) {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u))) {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0) {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize) {
        if (requestedSize < oldSize) {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size()) {
        GuestHeapBlock& next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr) {
            const uint64_t combined =
                static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) + static_cast<uint64_t>(next.size);
            if (combined >= requestedSize) {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded) {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                } else {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u) {
        return 0u;
    }

    uint8_t* const rdram = m_memory.getRDRAM();
    const uint32_t copyBytes = std::min(oldSize, newSize);
    uint8_t* const dst = resolveGuestSpan(rdram, newAddr, copyBytes);
    const uint8_t* const src = resolveGuestSpan(static_cast<const uint8_t*>(rdram), oldAddr, copyBytes);
    if (dst && src)
        std::memmove(dst, src, copyBytes);

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr) {
    if (guestAddr == 0u) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const {
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const {
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const {
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment) {
    if (size == 0u) {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u) {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    uint32_t top = m_asyncCallbackStackTop;
    if (top > PS2_RETAIL_RAM_SIZE) {
        top = PS2_RETAIL_RAM_SIZE;
    }
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize) {
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    if (base < m_asyncCallbackStackFloor || base >= top) {
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

void PS2Runtime::excludeFromAsyncCallbackStacks(uint32_t low) {
    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    if (low < m_asyncCallbackStackTop)
        m_asyncCallbackStackTop = low & ~(kGuestHeapDefaultAlignment - 1u);
}

Ps2AliasWatchFn g_ps2AliasWatch = nullptr;

namespace {
const bool g_directScratchpadAccess = [] {
    const char* value = std::getenv("PS2X_TERRAIN_BUS_FAST");
    if (value && std::strcmp(value, "0") == 0)
        return false;
    std::fputs("[terrain-scratch] direct access active\n", stderr);
    return true;
}();

template <typename T>
uint8_t* alignedScratchpad(PS2Memory& memory, uint32_t address) {
    static_assert(PS2_SCRATCHPAD_BASE % sizeof(T) == 0 && PS2_SCRATCHPAD_SIZE % sizeof(T) == 0);
    if (g_directScratchpadAccess && (address & (sizeof(T) - 1)) == 0 && ps2IsScratchpadAddress(address))
        return memory.getScratchpad() + ps2ScratchpadOffset(address);
    return nullptr;
}

inline void aliasAccess(R5900Context* ctx, uint32_t& vaddr, uint32_t bytes, bool write) {
    if (g_ps2AliasWatch && ps2IsAlias(vaddr)) {
        g_ps2AliasWatch(ctx, vaddr, bytes, write);
        vaddr &= ~kPs2AliasMask;
    }
}

// DRAKAN_SLOW_MEM_STATS=1 (diagnostic): the guest accesses that leave the generated code's RAM fast path, by region,
// printed every 5 s ([slow-mem]).
struct SlowMemStats {
    bool on = [] {
        const char* e = std::getenv("DRAKAN_SLOW_MEM_STATS");
        return e && e[0] == '1';
    }();
    std::atomic<uint64_t> n[6] = {}; // scratchpad, I/O 0x1000xxxx, VU 0x1100xxxx, GS 0x1200xxxx, RAM, other
    std::atomic<uint64_t> total{0};
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    void count(uint32_t vaddr, bool write) {
        const uint32_t p = vaddr & 0x1FFFFFFFu;
        const int r = ps2IsScratchpadAddress(vaddr)               ? 0
                      : (p >> 16) >= 0x1000 && (p >> 16) < 0x1100 ? 1
                      : (p >> 16) >= 0x1100 && (p >> 16) < 0x1200 ? 2
                      : (p >> 16) >= 0x1200 && (p >> 16) < 0x1300 ? 3
                      : p < PS2_RAM_SIZE                          ? 4
                                                                  : 5;
        n[r].fetch_add(1, std::memory_order_relaxed);
        (void)write;
        if ((total.fetch_add(1, std::memory_order_relaxed) & 0xFFFF) == 0) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last > std::chrono::seconds(5)) {
                last = now;
                std::fprintf(stderr, "[slow-mem] scratch=%llu io=%llu vu=%llu gs=%llu ram=%llu other=%llu\n",
                             (unsigned long long)n[0].load(), (unsigned long long)n[1].load(),
                             (unsigned long long)n[2].load(), (unsigned long long)n[3].load(),
                             (unsigned long long)n[4].load(), (unsigned long long)n[5].load());
            }
        }
    }
};
SlowMemStats g_slowMem;
#define PS2X_SLOW_MEM(addr, write)                                                                                     \
    if (g_slowMem.on)                                                                                                  \
    g_slowMem.count(addr, write)
} // namespace

uint8_t PS2Runtime::Load8(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr) {
    aliasAccess(ctx, vaddr, 1, false);
    PS2X_SLOW_MEM(vaddr, false);
    try {
        return m_memory.read8(vaddr);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr) {
    aliasAccess(ctx, vaddr, 2, false);
    PS2X_SLOW_MEM(vaddr, false);
    try {
        return m_memory.read16(vaddr);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr) {
    aliasAccess(ctx, vaddr, 4, false);
    PS2X_SLOW_MEM(vaddr, false);
    try {
        // VIF1 / GIF status read by the flip routine's readiness test with the frame queue on: see
        // runtime/ps2_readback.h.
        if (const uint32_t io = vaddr & 0x1FFFFFFFu; io >= 0x10003000u && io < 0x10003E00u && ctx &&
                                                     ps2x_readback::flipReadyRead(ctx->pc) &&
                                                     vu1async::renderQueueEnabled() && !vu1async::onWorker()) {
            static thread_local std::unordered_map<uint32_t, uint32_t> idleValues;
            if (vu1async::g_pending.load(std::memory_order_acquire) != 0) {
                if (const auto known = idleValues.find(io); known != idleValues.end()) {
                    ps2x_readback::state().flipReadyAnswered.fetch_add(1, std::memory_order_relaxed);
                    return known->second;
                }
            }
            const uint32_t value = m_memory.read32(vaddr); // waits for the worker
            idleValues[io] = value;
            return value;
        }
        if (const uint8_t* scratch = alignedScratchpad<uint32_t>(m_memory, vaddr)) {
            uint32_t value;
            std::memcpy(&value, scratch, sizeof(value));
            return value;
        }
        return m_memory.read32(vaddr);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr) {
    aliasAccess(ctx, vaddr, 8, false);
    PS2X_SLOW_MEM(vaddr, false);
    try {
        // GS CSR read by the FINISH poll of a store-image routine: see runtime/ps2_readback.h.
        if (vaddr == 0x12001000u && ctx && ps2x_readback::eagerFinish(ctx->pc))
            return m_memory.read64(vaddr) | 0x2ull;
        return m_memory.read64(vaddr);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr) {
    aliasAccess(ctx, vaddr, 16, false);
    PS2X_SLOW_MEM(vaddr, false);
    if (const uint8_t* scratch = alignedScratchpad<__m128i>(m_memory, vaddr))
        return _mm_loadu_si128(reinterpret_cast<const __m128i*>(scratch));
    try {
        return m_memory.read128(vaddr);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

void PS2Runtime::Store8(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr, uint8_t value) {
    aliasAccess(ctx, vaddr, 1, true);
    PS2X_SLOW_MEM(vaddr, true);
    ps2TraceGuestWrite(rdram, vaddr, 1u, value, 0u, "WRITE8", ctx);
    try {
        m_memory.write8(vaddr, value);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr, uint16_t value) {
    aliasAccess(ctx, vaddr, 2, true);
    PS2X_SLOW_MEM(vaddr, true);
    ps2TraceGuestWrite(rdram, vaddr, 2u, value, 0u, "WRITE16", ctx);
    try {
        m_memory.write16(vaddr, value);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr, uint32_t value) {
    aliasAccess(ctx, vaddr, 4, true);
    PS2X_SLOW_MEM(vaddr, true);
    ps2TraceGuestWrite(rdram, vaddr, 4u, value, 0u, "WRITE32", ctx);
    try {
        if (uint8_t* scratch = alignedScratchpad<uint32_t>(m_memory, vaddr))
            std::memcpy(scratch, &value, sizeof(value));
        else
            m_memory.write32(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr, uint64_t value) {
    aliasAccess(ctx, vaddr, 8, true);
    PS2X_SLOW_MEM(vaddr, true);
    ps2TraceGuestWrite(rdram, vaddr, 8u, value, 0u, "WRITE64", ctx);
    try {
        m_memory.write64(vaddr, value);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t* rdram, R5900Context* ctx, uint32_t vaddr, __m128i value) {
    aliasAccess(ctx, vaddr, 16, true);
    PS2X_SLOW_MEM(vaddr, true);
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i*>(_parts), value);
    ps2TraceGuestWrite(rdram, vaddr, 16u, _parts[0], _parts[1], "WRITE128", ctx);
    if (uint8_t* scratch = alignedScratchpad<__m128i>(m_memory, vaddr)) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(scratch), value);
        return;
    }
    try {
        m_memory.write128(vaddr, value);
    } catch (const std::exception&) {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t* rdram, R5900Context* ctx, uint32_t dPcrValue, uint32_t dStatValue,
                                         uint32_t tadr, uint32_t chcr) {
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    if (m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr)) {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr)) {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop() {
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler) {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const {
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler& PS2Runtime::eeScheduler() {
    return *m_eeScheduler;
}

const EeScheduler& PS2Runtime::eeScheduler() const {
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event) {
    m_eeScheduler->postEvent(event);
}

void PS2Runtime::reportBadResume(uint32_t pc, uint32_t functionStart) noexcept {
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 50)
        std::fprintf(
            stderr,
            "[bad-resume] function 0x%x entered at pc=0x%x without a resume label (restarts from its prologue)\n",
            functionStart, pc);
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept {
    return m_eeScheduler->checkpointDue(cycles);
}

bool PS2Runtime::cpFlush(uint32_t cycles) noexcept {
    m_cpAccum = 0u;
    return m_eeScheduler->checkpointDue(cycles);
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc) {
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u, 0,
                             [resumePc](R5900Context& context) { context.pc = resumePc; });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument) {
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId) {
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end()) {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId) {
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t& handler) const {
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end()) {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t* rdram, uint32_t syscallNumber, uint32_t handler) {
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u) {
        m_eeSyscallOverrides.erase(syscallNumber);
    } else {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit) {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u) {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    } else {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t* rdram) {
    if (!rdram) {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses) {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto& [syscallNumber, handler] : m_eeSyscallOverrides) {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit) {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context* ctx) {
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

// What run()'s pieces share: the raylib frame texture and per-run debug state.
struct PS2Runtime::RunLoopState {
    // A blank image to use as a framebuffer (the raylib texture needs an OpenGL context: not created when the native
    // D3D11 window is used)
    Texture2D frameTex{};
    std::atomic<bool> gameThreadFinished{false};
    std::thread gameThread;
    PcProfiler profiler;
    uint64_t tick = 0;
    bool screenshotTaken = false;
};

// Reset the guest-facing kernel state and the boot registers: a0/a1 = 0 (no argc/argv), sp at the top of retail RAM.
void PS2Runtime::prepareRun() {
    m_stopRequested.store(false, std::memory_order_relaxed);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RETAIL_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);
}

// The game thread: the EE scheduler runs every guest thread on it until the game ends or a stop is requested.
void PS2Runtime::runGameThread(std::atomic<bool>& finished) {
    ThreadNaming::SetCurrentThreadName("GameThread");
#if defined(_WIN32)
    // Guest calls nest as host calls on this thread, so a runaway guest recursion ends in EXCEPTION_STACK_OVERFLOW.
    // Without a guarantee the unhandled-exception filter (drakan_crash.cpp: guest pc / ra, minidump) has only a few KB
    // left and the crash is silent; reserve room for it.
    {
        unsigned long guarantee = 256u * 1024u;
        if (!SetThreadStackGuarantee(&guarantee))
            std::fprintf(stderr, "[run] SetThreadStackGuarantee failed\n");
    }
#endif
    drakan_input::boostThread(drakan_input::ThreadRole::Frame);
    try {
        m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
        m_eeScheduler->run();
        uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
        RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc << " RA=0x"
                                                  << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0))
                                                  << std::dec << std::endl);
    } catch (const std::exception& e) {
        drakan_issue::markCrash();
        std::cerr << "Error during program execution: " << e.what() << std::endl;
    } catch (...) {
        drakan_issue::markCrash();
        std::cerr << "Error during program execution: unknown exception" << std::endl;
    }
    finished.store(true, std::memory_order_release);
}

// The host (present) thread's loop: input, diagnostics, then one frame presented. The game itself runs on the game
// thread; this loop ends when the window closes, a stop is requested or the game thread returns.
void PS2Runtime::run() {
    prepareRun();
    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    RunLoopState state;
    if (!m_gs.d3d11Active()) {
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
        state.frameTex = LoadTextureFromImage(blank);
        UnloadImage(blank);
    }

    {
        const std::string affinity = drakan_input::applyProcessAffinity(
            drakan_cfg::getString("general", "cpu_affinity", "DRAKAN_CPU_AFFINITY", "auto"));
        if (!affinity.empty())
            std::fprintf(stderr, "%s\n", affinity.c_str());
    }
    drakan_input::boostThread(drakan_input::ThreadRole::Frame); // this (host + present) thread
    state.gameThread = std::thread([this, &state]() { runGameThread(state.gameThreadFinished); });

#if defined(_WIN32)
    drakan_fpsmeter::setThreads(state.gameThread.native_handle(), nullptr); // FPS counter (detailed): EE thread load
#endif
    ps2perf::start(
#if defined(_WIN32)
        state.gameThread.native_handle(),
#else
        nullptr, // Native handle profiling is currently implemented only on Windows.
#endif
        [](void* u) -> uint64_t { return static_cast<PS2Runtime*>(u)->eeScheduler().currentVSyncTick(); }, this);

    state.profiler.startFromEnvironment(*m_eeScheduler);
    StallWatchdog watchdog(*m_eeScheduler, m_memory, formatDispatchHistory);
    while (!isStopRequested() && !state.gameThreadFinished.load(std::memory_order_acquire)) {
#if defined(__EMSCRIPTEN__)
        emscripten_current_thread_process_queued_calls();
        if (drakanWebStopRequested())
            requestStop();
#endif
        if (!m_nativeWindow)
            ps2PollHostPad();
        if (!watchdog.poll()) { // PS2X_MAX_SECONDS
            requestStop();
            break;
        }
        PS2_IF_AGRESSIVE_LOGS({
            if ((++state.tick % 120) == 0) {
                const GSRegisters& gs = m_memory.gs();
                const auto eeSnapshot = m_eeScheduler->snapshot();
                RUNTIME_LOG("[run:tick] tick="
                            << state.tick << " pc=0x" << std::hex << m_debugPc.load() << " ra=0x" << m_debugRa.load()
                            << " sp=0x" << m_debugSp.load() << " gp=0x" << m_debugGp.load() << " dispfb1=0x"
                            << gs.dispfb1 << " display1=0x" << gs.display1 << std::dec
                            << " activeThreads=" << eeSnapshot.threads.size() << " dma=" << m_memory.dmaStartCount()
                            << " gif=" << m_memory.gifCopyCount() << " gsw=" << m_memory.gsWriteCount()
                            << " vif=" << m_memory.vifWriteCount() << std::endl);
            }
        });
        if (m_gs.d3d11Active()) {
            if (pumpNativeWindow()) {
                RUNTIME_LOG("[run] window close requested, breaking out of loop");
                requestStop();
                break;
            }
            continue;
        }
        presentRaylibFrame(state);
#if !defined(__EMSCRIPTEN__)
        printFrameMetrics();
        takeRequestedScreenshot(state, watchdog.secondsSinceStart());
        if (WindowShouldClose()) {
            RUNTIME_LOG("[run] window close requested, breaking out of loop");
            requestStop();
            break;
        }
#endif
    }

    shutdownRun(state);
}

// D3D11 backend: the swapchain lives on the native top-level window. Only its messages are pumped here; the present
// (vsync / frame-latency object / limiter) paces the loop. Returns true when the window asked to close.
bool PS2Runtime::pumpNativeWindow() {
#if defined(PS2X_HAVE_GSR)
    if (m_nativeWindow)
        drakan_win::pump();
    else
#endif
        PollInputEvents();
    m_gs.hostTick(); // Alt+Enter / F11 fullscreen, resize and present of the latched frame happen inside
#if defined(PS2X_HAVE_GSR)
    if (m_nativeWindow && drakan_win::closeRequested())
        return true;
#endif
#if defined(__EMSCRIPTEN__)
    return false;
#else
    return !m_nativeWindow && WindowShouldClose();
#endif
}

// The raylib (OpenGL) path: upload the guest frame, draw it 4:3 letterboxed, then the debug and portable UI.
void PS2Runtime::presentRaylibFrame(RunLoopState& state) {
    Texture2D& frameTex = state.frameTex;
    uint32_t presentWidth = FB_WIDTH;
    uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
    using PresentClock = std::chrono::steady_clock;
    const bool profilePresent = drakan_presentation::g_frameMetrics.enabled();
    const auto presentStart = profilePresent ? PresentClock::now() : PresentClock::time_point{};
    UploadFrame(frameTex, this, presentWidth, presentHeight);
    const auto presentUploaded = profilePresent ? PresentClock::now() : PresentClock::time_point{};

    int surfaceWidth = GetScreenWidth(), surfaceHeight = GetScreenHeight();
#if defined(__EMSCRIPTEN__)
    drakanWebSurfaceSize(surfaceWidth, surfaceHeight);
#endif
    BeginDrawing();
#if defined(__EMSCRIPTEN__)
    // GLFW resize callbacks run on the UI thread. Re-establish the window render state here so a DPR/fullscreen
    // change cannot leave the GL viewport or projection at the previous CSS size.
    rlViewport(0, 0, surfaceWidth, surfaceHeight);
    rlMatrixMode(RL_PROJECTION);
    rlLoadIdentity();
    rlOrtho(0.0, surfaceWidth, surfaceHeight, 0.0, 0.0, 1.0);
    rlMatrixMode(RL_MODELVIEW);
    rlLoadIdentity();
#endif
    ClearBackground(BLACK);
    const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
    const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
    const float screenWidth = static_cast<float>(surfaceWidth);
    const float screenHeight = static_cast<float>(surfaceHeight);
    // PS2 display pixels are not square. The native presentation is 4:3 even when DISPFB contains a 512-square image.
#if defined(__ANDROID__)
    const float aspect = drakan_ws::hostTick(screenWidth / std::max(1.0f, screenHeight));
#else
    const float aspect = 4.0f / 3.0f;
#endif
    const float dstHeight = std::min(screenHeight, screenWidth / aspect);
    const float dstWidth = dstHeight * aspect;
    const Rectangle srcRect{0.0f, 0.0f, srcWidth, srcHeight};
    const Rectangle dstRect{(screenWidth - dstWidth) * 0.5f, (screenHeight - dstHeight) * 0.5f, dstWidth, dstHeight};
#if !defined(PS2X_HAVE_PORTABLE_UI)
    DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
#else
    (void)srcRect;
    drakan_settings_host::drawPortableFrame(frameTex.id, presentWidth, presentHeight, dstRect.x, dstRect.y,
                                            dstRect.width, dstRect.height);
#endif
    const auto presentDrawn = profilePresent ? PresentClock::now() : PresentClock::time_point{};
    if (m_debugUiInitialized && m_debugUiDrawCallback) {
        m_debugUiDrawCallback(*this, m_debugUiUserData);
    }
#if defined(PS2X_HAVE_PORTABLE_UI)
    drakan_settings_host::drawPortableUi(*this, surfaceWidth, surfaceHeight, frameTex.id);
#endif
    const auto presentUi = profilePresent ? PresentClock::now() : PresentClock::time_point{};
    EndDrawing();
    if (!profilePresent)
        return;
    // Frame metrics on: where the present's time goes, summed over 2 s.
    const auto now = PresentClock::now();
    struct PresentProfile {
        PresentClock::time_point last = PresentClock::now();
        unsigned frames = 0;
        double upload = 0, draw = 0, ui = 0, swap = 0;
    };
    static PresentProfile profile;
    const auto ms = [](auto time) { return std::chrono::duration<double, std::milli>(time).count(); };
    ++profile.frames;
    profile.upload += ms(presentUploaded - presentStart);
    profile.draw += ms(presentDrawn - presentUploaded);
    profile.ui += ms(presentUi - presentDrawn);
    profile.swap += ms(now - presentUi);
    if (now - profile.last >= std::chrono::seconds(2)) {
        std::fprintf(stderr, "[portable-present-times] frames=%u uploadMs=%.3f drawMs=%.3f uiMs=%.3f swapMs=%.3f\n",
                     profile.frames, profile.upload, profile.draw, profile.ui, profile.swap);
        profile = {};
    }
}

#if !defined(__EMSCRIPTEN__)
// Frame metrics on: the frame-time histogram once a second.
void PS2Runtime::printFrameMetrics() {
    if (!drakan_presentation::g_frameMetrics.enabled())
        return;
    static auto lastMetrics = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - lastMetrics < std::chrono::seconds(1))
        return;
    const auto& metrics = drakan_presentation::g_frameMetrics;
    const double stamp = std::chrono::duration<double>(now.time_since_epoch()).count();
    std::fprintf(stderr,
                 "[frame-metrics] stamp=%.9f flips=%llu updates=%llu gameSeconds=%.9f invalid=%llu "
                 "uploads=%llu uploadErrors=%llu bins=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu "
                 "uploadBins=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                 stamp, (unsigned long long)drakan_presentation::g_frameClock.completedFrames(),
                 (unsigned long long)metrics.updates(), metrics.gameSeconds(), (unsigned long long)metrics.invalid(),
                 (unsigned long long)metrics.uploads(), (unsigned long long)metrics.uploadErrors(),
                 (unsigned long long)metrics.bucket(0), (unsigned long long)metrics.bucket(1),
                 (unsigned long long)metrics.bucket(2), (unsigned long long)metrics.bucket(3),
                 (unsigned long long)metrics.bucket(4), (unsigned long long)metrics.bucket(5),
                 (unsigned long long)metrics.bucket(6), (unsigned long long)metrics.bucket(7),
                 (unsigned long long)metrics.uploadBucket(0), (unsigned long long)metrics.uploadBucket(1),
                 (unsigned long long)metrics.uploadBucket(2), (unsigned long long)metrics.uploadBucket(3),
                 (unsigned long long)metrics.uploadBucket(4), (unsigned long long)metrics.uploadBucket(5),
                 (unsigned long long)metrics.uploadBucket(6), (unsigned long long)metrics.uploadBucket(7));
    lastMetrics = now;
}

// PS2X_SCREENSHOT_PATH=<file>: F12 saves the window there; PS2X_SCREENSHOT_AT=<seconds> also takes one shot then.
void PS2Runtime::takeRequestedScreenshot(RunLoopState& state, double secondsSinceStart) {
    const char* shot = std::getenv("PS2X_SCREENSHOT_PATH");
    if (!shot)
        return;
    const char* at = std::getenv("PS2X_SCREENSHOT_AT");
    const bool timed = !state.screenshotTaken && at && secondsSinceStart >= std::atof(at);
    if (timed || IsKeyPressed(KEY_F12)) {
        Image capture = LoadImageFromScreen();
        ExportImage(capture, shot);
        UnloadImage(capture);
        state.screenshotTaken = true;
    }
}
#endif

// Ends the run: audio first, then the game thread (given 3 s), the debug / portable UI, the renderer and the window,
// then the end-of-run statistics.
void PS2Runtime::shutdownRun(RunLoopState& state) {
    const auto shutdownStart = std::chrono::steady_clock::now();
    drakanShutdownAudio(); // fade out + stop the output first: nothing clicks while the threads wind down
    requestStop();
    state.profiler.stop();
    if (state.gameThread.joinable()) {
        // The EE thread normally ends at once; a guest thread stuck in a host wait must not keep the window (and the
        // process) alive.
        const auto t0 = std::chrono::steady_clock::now();
        while (!state.gameThreadFinished.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3))
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (state.gameThreadFinished.load(std::memory_order_acquire))
            state.gameThread.join();
        else {
            std::cerr << "[run] game thread did not stop within 3 s, exiting anyway" << std::endl;
            state.gameThread.detach();
#if defined(PS2X_HAVE_GSR)
            if (m_nativeWindow)
                drakan_win::destroy();
#endif
#if defined(_WIN32)
            drakan_log::flush();
#endif
            std::_Exit(0);
        }
    }

    if (m_debugUiInitialized && m_debugUiShutdownCallback) {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
#if defined(PS2X_HAVE_PORTABLE_UI)
    drakan_settings_host::shutdownPortableUi();
#endif
    if (state.frameTex.id)
        UnloadTexture(state.frameTex);
    const auto rendererStart = std::chrono::steady_clock::now();
    m_gs.shutdownD3D11();
    const auto rendererEnd = std::chrono::steady_clock::now();
#if defined(PS2X_HAVE_GSR)
    if (m_nativeWindow) {
        drakan_win::destroy();
        m_nativeWindow = false;
    } else
#endif
        CloseWindow();
    const auto windowEnd = std::chrono::steady_clock::now();
    drakanShutdownHle(*this);
    const auto hleEnd = std::chrono::steady_clock::now();

    if (vu1check::shadowRequested()) { // DRAKAN_VERTEX_SHADOW: the totals of the comparison
        vu1async::sync();
        vu1check::shadowFinish();
    }
    if (const char* batch = std::getenv("DRAKAN_VU_BATCH"); batch && batch[0] && batch[0] != '0') {
        vu1async::sync();
        vu1async::printStats();
    }
    {
        // Where the time after a quit goes (the rest, up to the end of the process, is the process teardown in main).
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::fprintf(stderr, "[run] shutdown: threads %.0f ms, renderer %.0f ms, window %.0f ms, HLE %.0f ms\n",
                     ms(shutdownStart, rendererStart), ms(rendererStart, rendererEnd), ms(rendererEnd, windowEnd),
                     ms(windowEnd, hleEnd));
    }
    if (auto& rb = ps2x_readback::state(); rb.reads.load() != 0)
        std::fprintf(stderr,
                     "[readback] %llu reads (%llu bytes, %.1f ms waited), FINISH polls %llu, answered at once %llu, "
                     "late %llu, first reads %llu, verified %llu, different %llu\n",
                     (unsigned long long)rb.reads.load(), (unsigned long long)rb.readBytes.load(),
                     rb.waitNs.load() * 1e-6, (unsigned long long)rb.finishPolls.load(),
                     (unsigned long long)rb.eagerFinish.load(), (unsigned long long)rb.lateServed.load(),
                     (unsigned long long)rb.lateMissed.load(), (unsigned long long)rb.verified.load(),
                     (unsigned long long)rb.verifyDifferent.load());
    RUNTIME_LOG("[run] exiting loop");
}
