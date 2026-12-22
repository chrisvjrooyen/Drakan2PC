// Drakan: mouse + keyboard (+XInput) input. Glue between the standalone module decomp/runtime/input (namespace
// drakan_input) and the recompiled game:
//   * libpad (scePadRead & co, linked into the game) is replaced: the game never touches padman, the 32-byte DualShock
//     sample is synthesised from the host input,
//   * after-hooks on PadMgr_Update (0x1e3970) and Camera_UpdateLook (0x44e4a8) deliver direct mouse look and the
//     ACT:/CMD: command bindings / menu cursor.
//
// Environment:
//   DRAKAN_INPUT=0            keep the stock PS2Recomp scePad stubs (keyboard Z/X/C/V ... + raylib gamepad)
//   DRAKAN_INPUT_INI=<path>   configuration file (default: drakan_input.ini next to the exe, created if missing)
//   DRAKAN_INPUT_SCRIPT=<f>   test mode: host input comes from a script (see runtime/input/include/input/Script.h)
//   DRAKAN_INPUT_MENU=0|1     force gameplay (0) or menu (1) mode instead of the automatic detection
//   DRAKAN_INPUT_LOG=<n>      log the player/camera state every n frames (and the first hook calls)
//   DRAKAN_AUTOPRESS=<ms>, DRAKAN_AUTOPRESS_UNTIL=<ms>   tap Start+Cross for 150 ms every period (headless menu
//   navigation)
#if defined(PS2X_HAVE_DRAKAN_INPUT) || defined(PS2X_HAVE_PORTABLE_UI)
#include "runtime/ee_no_preempt.h"
#include "drakan_guest_layout.h"
#include "ps2_runtime.h"
#include "runtime/guest_access.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include "input/DragonLock.h"
#include "input/DrakanInput.h"
#include "drakan_settings_host.h"
#include "drakan_debug_menu.h"
#include "drakan_game.h"
#include "drakan_guest_call.h"
#include "drakan_dual_wield.h"
#include "drakan_menus.h"
#include "drakan_save_pages_policy.h"
#include "drakan_alwarren_flames.h"
#include "drakan_lifecycle.h"
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
#include "drakan_ghost.h"
#include "drakan_intro_movie.h"
#include "drakan_arena.h"
#include "drakan_crystals.h"
#include "drakan_dragon_breath.h"
#include "drakan_playtest.h"
#include "drakan_coop.h"
#include "drakan_netplay.h"
#include "drakan_netplay_policy.h"
#include "drakan_pvp.h"
#include "drakan_world.h"
#endif
#include "drakan_pause.h"
#include "drakan_config.h"
#include "drakan_window.h"
#if defined(__EMSCRIPTEN__) && defined(PS2X_HAVE_DRAKAN_INPUT)
#include "drakan_input_web.h"
#elif !defined(_WIN32) && defined(PS2X_HAVE_DRAKAN_INPUT)
#include "drakan_input_glfw.h"
#endif
#include "drakan_combat_audit.h"
#include "drakan_parry_audit.h"
#include "drakan_quick_inventory.h"
#include "drakan_inventory_views.h"
#include "drakan_inventory_views_policy.h"
#include "drakan_tab_screen.h"
#include "drakan_tab_preview_policy.h"
#include "drakan_save_previews.h"
#include "drakan_save_guard.h"
#include "drakan_region.h"
#include "drakan_rift_boss.h"
#include "world/Snapshot.h"
#include "drakan_input_flow.h"
#include "drakan_widescreen.h"
#include "gameui/Addresses.h"
#include "gameui/Reader.h"
#include "world/Addresses.h"
#include "input/NativeInventoryFeedback.h"
#include "input/QuickSlots.h"
#include "drakan_present_clock.h"
#include "drakan_scene_camera.h"
#include <gsr/gsr.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <stdexcept>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>

// raylib (declared here to keep <windows.h> and raylib.h apart)
extern "C" void SetExitKey(int key);
extern "C" void SetWindowPosition(int x, int y);
extern "C" void* GetWindowHandle(void);
// The D3D11 backend runs in a native window (drakan_window); raylib's window only exists for the software GS reference
// path.
static void* hostHwnd() {
#if defined(_WIN32)
    return drakan_win::handle() ? drakan_win::handle() : GetWindowHandle();
#elif defined(PS2X_HAVE_DRAKAN_INPUT)
    return drakan_win::handle();
#else
    return nullptr;
#endif
}

#ifdef PS2X_HAVE_DRAKAN_INPUT
void drakanInputSetScriptClientSize() {
    int width = 0, height = 0;
    drakan_input::windowClientSize(hostHwnd(), &width, &height);
    drakan_input::module().setScriptClientSize(width, height);
}
#endif

extern std::atomic<bool> g_drakanMovieSeen; // drakan_overrides.cpp

void drakanPublishLiveInput(uint8_t* rdram, int screen, bool gameplay, int playRun);

namespace {
using namespace drakan_input;

constexpr uint32_t kPadInit = 0x4b0948u, kPadPortOpen = 0x4b0ba8u, kPadRead = 0x4b0ef8u, kPadGetState = 0x4b0f78u,
                   kPadSetMainMode = 0x4b1490u, kPadSetActDirect = 0x4b1548u,
                   kPadMgrUpdate = drakan_layout::fn::kPadMgrUpdate, kCameraUpdateLook = 0x44e4a8u,
                   kCameraFollowTick = 0x41f848u, kBowLaunch = 0x20e6c8u;

// Bow diagnostics switches, read once: the bow hooks below run on every call of the player's update and getenv walks
// the environment each time.
bool bowLog() {
    static const bool on = drakan_cfg::diagnosticValue("DRAKAN_BOW_LOG") != nullptr;
    return on;
}
bool bowLog2() {
    static const bool on = drakan_cfg::diagnosticValue("DRAKAN_BOW_LOG2") != nullptr;
    return on;
}

PS2Runtime::RecompiledFunction g_origPadMgrUpdate = nullptr, g_origCameraLook = nullptr;
PS2Runtime::RecompiledFunction g_origCameraFollow = nullptr, g_origBowLaunch = nullptr;
// The follow tick's own world tests (SCES-500.06) and the target they returned in the tick that is running (EE
// thread).
PS2Runtime::RecompiledFunction g_origCameraRays = nullptr, g_origCameraObjects = nullptr;
constexpr uint32_t kCameraRays = 0x21ad48u, kCameraObjects = 0x21b280u;
uint32_t g_followCamera = 0;
bool g_followTarget = false;
float g_followTargetAt[3] = {};
PS2Runtime::RecompiledFunction g_origBowAttackReset = nullptr, g_origPlayerMotion = nullptr;
PS2Runtime::RecompiledFunction g_origBowSightController = nullptr, g_origBowSightGuard = nullptr;
PS2Runtime::RecompiledFunction g_origBowSightClose = nullptr, g_origBowSightFinalize = nullptr;
bool g_bowSightControls = false;
PS2Runtime::RecompiledFunction g_origBowSightAxis = nullptr;
PS2Runtime::RecompiledFunction g_origNoArrows = nullptr;
PS2Runtime::RecompiledFunction g_parryOriginal[4] = {};
using ParryReduction = drakan_parry_audit::PendingReduction;
ParryReduction g_parryPending[64] = {};
const drakan_parry_audit::Layout kParryAuditLayout = [] {
    using drakan_region::guestAddress;
    const auto& region = drakan_region::build();
    return drakan_parry_audit::Layout{guestAddress(drakan_layout::kEngineContextPtr),
                                      guestAddress(drakan_layout::kPlayerStats),
                                      guestAddress(drakan_layout::kHpKey),
                                      guestAddress(0x192e48u),
                                      guestAddress(0x314ed0u),
                                      region.frame.playerMotionFlags,
                                      region.combat.parryFlags,
                                      region.bow.shotChannel,
                                      region.camera.playerLeftHolder,
                                      region.camera.playerRightHolder,
                                      region.combat.equipmentSlots};
}();
template <int N>
void hookParry(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    using namespace drakan_parry_audit;
    const Ram r{rdram, kParryAuditLayout};
    const auto p = getRegU32(c, 4), arg = getRegU32(c, 5), attacker = getRegU32(c, 6);
    const auto ra = getRegU32(c, 31), stack = getRegU32(c, 29), id = ++serial;
    const int thread = rt->eeScheduler().currentThreadId();
    ParryReduction* pending = thread >= 0 && thread < 64 ? &g_parryPending[thread] : nullptr;
    if constexpr (N == 3) {
        // 0x314ab0 may yield and resume through many aliases. Correlate at
        // its leaf HP setter instead of treating a C++ return as completion.
        // Native 0x314ec8: stats=a0, newHP=a1, s1=damage, s3=Rynn, s5=&damage.
        const ParryReduction saved = pending ? *pending : ParryReduction{};
        const int hpBefore = r.hp();
        const bool match = hpUpdateMatches(r, saved, ra, p, int32_t(arg), getRegU32(c, 19), stack,
                                           int32_t(getRegU32(c, 17)), getRegU32(c, 21));
        if (pending)
            *pending = {};
        if (match)
            state(r, "hp-enter", saved.player, saved.id, saved.id, saved.attacker, saved.incoming, saved.result,
                  hpBefore);
        g_parryOriginal[N](rdram, c, rt);
        if (match)
            state(r, "hp-exit", saved.player, saved.id, saved.id, saved.attacker, saved.incoming, saved.result,
                  hpBefore, c->pc == ra);
        return;
    }
    const int hpBefore = r.hp();
    const int incoming = int32_t(arg);
    if constexpr (N == 2) {
        if (pending)
            *pending = {};
        state(r, "reduce-enter", p, id, id, attacker, incoming, 0, hpBefore);
    }
    g_parryOriginal[N](rdram, c, rt);
    const bool complete = c->pc == ra;
    if constexpr (N == 2) {
        const int result = int32_t(getRegU32(c, 2));
        state(r, "reduce-exit", p, id, id, attacker, incoming, result, hpBefore, complete);
        if (pending && complete && r.resource(r.u(p + 0x80)) == 0x10009)
            *pending = {id, p, attacker, stack, incoming, result};
    } else
        state(r, N == 0 ? "begin" : "tick", p, id, 0, 0, 0, 0, hpBefore, complete);
}
void installParryAudit(PS2Runtime& rt) {
    const char* env = std::getenv("DRAKAN_PARRY_AUDIT");
    if (!env || std::strcmp(env, "1") != 0)
        return;
    using drakan_region::guestAddress;
    const uint32_t addresses[] = {guestAddress(0x3016e8u), guestAddress(0x303ff8u), guestAddress(0x314578u),
                                  guestAddress(0x3d5710u)};
    PS2Runtime::RecompiledFunction hooks[] = {hookParry<0>, hookParry<1>, hookParry<2>, hookParry<3>};
    for (int i = 0; i < 4; ++i) {
        g_parryOriginal[i] = rt.lookupFunction(addresses[i]);
        if (!g_parryOriginal[i])
            return;
    }
    drakan_parry_audit::enabled = true;
    for (int i = 0; i < 4; ++i)
        rt.replaceFunction(addresses[i], hooks[i]);
    std::fprintf(stderr, "[parry] {\"kind\":\"installed\",\"version\":2,\"max_rows\":10000}\n");
}
std::atomic<uint32_t> g_player{0};
std::atomic<uint32_t> g_limits{0};
std::atomic<int> g_lookFrame{-100}; // frame number of the last Camera_UpdateLook call
std::atomic<int> g_lookCalls{0};
int g_menuForce = -1; // -1 auto, 0 gameplay, 1 menu
int g_logEvery = 0;
int g_hookLog = 0;
long g_autoPressMs = 0, g_autoPressUntil = 0;
bool g_autoPressSawTitle = false;
bool g_autoPressStopAfterLoad = false; // DRAKAN_AUTOPRESS_STOP_AFTER_LOAD=1: no taps once the first level has loaded
std::chrono::steady_clock::time_point g_t0;
std::FILE* g_lf = nullptr; // DRAKAN_INPUT_LOGFILE=<path>: our log lines go there (flushed) instead of stderr
int g_lastScreen = -2;
bool g_noScreenLayer = false; // DRAKAN_INPUT_SCREEN_LAYER=0: do not switch to the menu layer when a GUI screen is open
// GUI screen manager (0x4fb600, docs/reference/settings-menu.md / docs/journal/2026-10-17/crash-listener.md): active
// screen object at +0xc, its screen id at +0x18 (1,2,3,0x1b = message / yes-no boxes, 8 title, 0x17 pause menu, 9
// options ...). -1 = no active screen.
int activeScreenId(const uint8_t* rdram) {
    return drakan_input_flow::Reader({rdram, PS2_RAM_SIZE}).screen();
}
bool isMenuScreen(int id) {
    return drakan_input_flow::inMask(id, drakan_region::build().inputFlow.cursorScreens);
}
std::atomic<bool> g_dragon{false}; // live context actor, refreshed at every PadMgr update
void ilog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_lf ? g_lf : stderr, fmt, ap);
    va_end(ap);
    if (g_lf)
        std::fflush(g_lf);
}
bool g_debugKeys = false;
int g_skipBits = 0;
bool g_autoStart = false; // DRAKAN_INPUT_AUTOSTART=1: test aid, taps Cross/Start until the player is under control
int g_tapPad = 0;         // pad bits (active high, DualShock mask) tapped for the current frame
int g_playRun = 0;
// Harness only (DRAKAN_INPUT_LIVE=<command file>, scripts/harness/live_drive.py): a closed-loop driver appends input
// lines to the command file and reads guest state from this process. The block below says where the guest RAM is and
// how far the input has got; its host address is written once to <command file>.status ("status 0x<hex>"). Nothing
// here changes the game.
struct LiveStatus {
    char magic[16] = "DRAKAN_LIVE_V1";
    uint64_t rdram = 0;   // host address of guest RAM (guest address & PS2_RAM_MASK is the offset)
    uint64_t ramSize = 0; // PS2_RAM_SIZE
    int64_t frame = 0;    // input sample number (the live lines' clock)
    int64_t playRun = 0;  // consecutive gameplay samples (0 in a menu, cut scene or loading screen)
    int32_t screen = -1;  // active GUI screen id, -1 none
    int32_t gameplay = 0;
    uint64_t liveApplied = 0; // live input lines applied so far
    uint64_t seq = 0;         // bumped after each update
};
LiveStatus g_liveStatus;
bool g_live = false;
bool g_steady = false;
bool g_wasMenu = true;
QuickInventoryBridge g_quickInventory;
QuickSlotDriver g_quickSlots{drakan_region::quickSlotProfile()};
QuickInventoryGesture g_quickInventoryGesture;
QuickInventoryGesture::Sample g_quickInventorySample;
QuickBarStickStepper g_quickBarStick; // [gamepad] quick_bar_stick: the right stick steps the held bar
uint16_t g_quickBarStep = 0;          // D-pad bits pressed for the bar this update
bool g_quickBarStickOwned = false;    // the right stick is the bar's while it is held: center it for the game
uint16_t g_quickBarMask = 0;          // the bar's own step / confirm buttons, held released while the stick owns it
PS2Runtime::RecompiledFunction g_origQuickInventoryHasItems = nullptr;
uint32_t g_heldQuickInventoryCtl = 0, g_heldQuickInventoryIndex = 0;
bool g_quickWeaponSelected = false;
double nowS() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
}

std::atomic<unsigned> g_postsPending{0}; // RecompGuest::post() calls that have not returned yet
constexpr int kPauseScreenId = static_cast<int>(drakan_region::build().inputFlow.pauseScreen);

// Guest access on top of rdram; call() runs a recompiled function to completion on a copy of the current context.
static_assert(drakan_input::kGuestRamEnd == PS2_RAM_SIZE, "the input module's pointer bound must be the mapped RAM");

class RecompGuest final : public IGuest {
public:
    RecompGuest(uint8_t* rdram, R5900Context* ctx, PS2Runtime* rt) : m_rdram(rdram), m_ctx(ctx), m_rt(rt) {}
    void requestQuit() {
#if defined(PS2X_HAVE_DRAKAN_INPUT)
        drakan_win::requestClose();
#else
        m_rt->requestStop();
#endif
    }
    uint8_t read8(uint32_t a) override { return guest::read8(m_rdram, a); }
    uint32_t read32(uint32_t a) override { return guest::read32(m_rdram, a); }
    void write8(uint32_t a, uint8_t v) override { guest::write8(m_rdram, a, v); }
    void write32(uint32_t a, uint32_t v) override { guest::write32(m_rdram, a, v); }
    std::optional<uint32_t> callImmediate(const GuestCall& c) override {
        if (drakanInterceptQuickInventoryCommand(*this, c))
            return 1;
        const bool trace =
            c.addr == drakan_region::guestAddress(0x131fa8u) && drakan_cfg::diagnosticValue("DRAKAN_COMBAT_CALL_TRACE");
        const auto& registers = c.integerRegisters();
        if (trace)
            ilog("[combat-call] enter target=%x cmd=%x action=%x pressed=%u sp=%x\n", c.addr, registers[1],
                 registers[2], registers[3], getRegU32(m_ctx, 29));
        return drakan_guest::callImmediate(m_rdram, *m_ctx, *m_rt, c, {.trace = trace ? ilog : nullptr});
    }

    bool enqueueCall(const GuestCall& c) override { return drakan_guest::enqueueCall(*m_rt, c, g_postsPending); }
    bool postBusy() const override { return g_postsPending.load() > 0; }

    bool mapMarkerState(uint32_t record, int& state) {
        const auto result = drakan_guest::callImmediate(m_rdram, *m_ctx, *m_rt,
                                                        GuestCall(drakan_region::guestAddress(0x3937c8u)).arg(record),
                                                        {.maxDispatches = 16});
        if (!result)
            return false;
        state = static_cast<int32_t>(*result);
        return state == 0 || state == 2;
    }

private:
    uint8_t* m_rdram;
    R5900Context* m_ctx;
    PS2Runtime* m_rt;
};

// Modern Tab screen (drakan_tab_screen.inl), used by the view hooks and the native selector hooks.
void tabBegin(const uint8_t* ram, uint32_t screen, drakan_tab::HostKind kind);
void tabEnd(const char* why);
void tabNoteMarker(int quest, float x, float y);
void tabPublishMarkers();
void tabTick(RecompGuest& g);
void tabFrame(uint8_t* ram, R5900Context* c, PS2Runtime* rt, uint32_t screen);
float tabWorldCrop(RecompGuest& g, R5900Context* c);
void tabPlaceGrid(RecompGuest& g, uint32_t section);
void tabRestoreGrid(RecompGuest& g, uint32_t section = 0);
void tabCaptureGrid(RecompGuest& g, uint32_t section);
int tabSteerCell(RecompGuest& g, uint32_t ctl);
int tabSteerSpell();
bool tabMapDrawing();
drakan_views::MapLayout tabMapLayout(float x, float y, float w, float h, unsigned frameW, unsigned frameH);
// The modern screen's placement of the native grid for this Equipment draw (drakan_tab_screen.inl tabPlaceGrid).
struct TabGridPlace {
    uint32_t section = 0;
    float cw = 0, ch = 0, x0 = 0, y0 = 0;
    bool moved = false;
    bool hidden = false; // no target (another host page): the grid is not drawn
    drakan_views::Rect target;
};
TabGridPlace g_tabGrid;

// The multiplayer arena world mode (drakan_arena): no saving or loading, an empty journal.
inline bool arenaWorldMode() {
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    return drakan_arena::active();
#else
    return false;
#endif
}

// In a multiplayer session (a PvP arena or a co-op match): the inventory's Journal is disabled in both menus.
inline bool multiplayerSessionActive() {
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    return arenaWorldMode() || drakan_netplay::coopMatch();
#else
    return false;
#endif
}

// The current game is a campaign without spells (manifest `campaign_spells = false`, drakan_game::spellsEnabled): the
// Spells section of both inventory screens, the mana orb and bar and the casting are gone. Multiplayer keeps spells.
inline bool campaignSpellsOff() {
    return !drakan_game::spellsEnabled() && !multiplayerSessionActive();
}

// The current game is a campaign that shows no gold amount (manifest `campaign_gold_counter = false`,
// drakan_game::goldCounterShown): no gold in either inventory screen, on the modern Character page or in the PC pause
// menu. A PvP arena keeps the disc's screens like the drops (drakan_campaign_treasure.inl); co-op follows the campaign.
inline bool campaignGoldHidden() {
    return !drakan_game::goldCounterShown() && !arenaWorldMode();
}

#include "drakan_map_mouse_hooks.inl"
#include "drakan_inventory_content_hooks.inl"
#include "drakan_inventory_views.inl"
#include "drakan_bow_hud.inl"
#include "drakan_campaign_spells.inl"
#include "drakan_campaign_treasure.inl"
#include "drakan_tab_screen.inl"
int g_quickOperation = 0; // 1 save, 2 load; EE thread, native card transaction in progress
#include "drakan_pause_screen.inl"
#include "drakan_menu_screens.inl"

void menuSoundBoundary(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (const uint32_t sound = drakan_menu_screens::shared().uiSound.exchange(0))
        tabPlaySound(ram, c, rt, sound);
}
#include "drakan_quick_save.inl"

inline void ret(R5900Context* c, int32_t v) {
    SET_GPR_S32(c, 2, v);
    c->pc = getRegU32(c, 31);
}

// Capture the inventory plane while native draw has installed its UI camera.
// Selection runs through the game's ordinary selector, including its detail/preview updates.
PS2Runtime::RecompiledFunction g_origInventoryGrid = nullptr, g_origInventorySelect = nullptr;
PS2Runtime::RecompiledFunction g_origInventoryCategory = nullptr;
PS2Runtime::RecompiledFunction g_origInventoryBorder = nullptr, g_origInventoryMaterial = nullptr;
bool inventoryFeedbackAllowed(uint8_t* ram) {
    return activeScreenId(ram) == 0x15 && module().frame().focused && !module().suspended();
}
void hookInventoryBorder(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == drakan_region::guestAddress(0x2c8ff8) && inventoryFeedbackAllowed(ram)) {
        RecompGuest g(ram, c, rt);
        native_feedback::selectionBorder(g, getRegU32(c, 31), getRegU32(c, 8), getRegU32(c, 19),
                                         drakan_region::guestAddress(native_feedback::kSelectionBorderReturn));
    }
    g_origInventoryBorder(ram, c, rt);
}
// 42a4b0(section, object, matrix, 0, 0) draws one inventory mesh. Inside the item draw 434e80 it also draws the
// quick-slot marker (the object at section+0x80, a white-blue corner quad), which ended up inside the host views' icon
// crops. While a host view draws the grid that one call is skipped: nothing is written to guest memory, so nothing can
// outlive an interrupted draw (the earlier pointer swap could, commit 8715191). The host draws its own quick-slot mark.
bool quickSlotMarkerDraw(uint8_t* ram, R5900Context* c) {
    const uint32_t ra = getRegU32(c, 31), section = getRegU32(c, 4) & 0x1fffffffu, obj = getRegU32(c, 5);
    if (ra < guestAddress(0x434e80u) || ra >= guestAddress(0x435b00u) || !obj || section < 0x100000u ||
        section >= PS2_RAM_SIZE - 0x100u)
        return false;
    uint32_t marker = 0;
    std::memcpy(&marker, ram + section + 0x80, 4);
    return marker == obj && invHostDrawing();
}
void hookInventoryMaterial(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (drakan_region::supports(drakan_region::Feature::InventoryViews) && c->pc == guestAddress(0x42a4b0) &&
        quickSlotMarkerDraw(ram, c)) {
        static unsigned skips = 0;
        if (skips++ < 3)
            ilog("[tab-screen] quick-slot marker draw skipped (host view, ra %x)\n", getRegU32(c, 31));
        c->pc = getRegU32(c, 31);
        return;
    }
    const uint32_t caller = getRegU32(c, 31);
    const uint32_t categoryTintReturn = drakan_region::guestAddress(native_feedback::kCategoryTintReturn);
    if (c->pc == drakan_region::guestAddress(0x42a4b0) && caller == categoryTintReturn &&
        inventoryFeedbackAllowed(ram)) {
        RecompGuest g(ram, c, rt);
        native_feedback::categoryTint(g, caller, getRegU32(c, 6),
                                      module().menuMouse().inventoryCategoryHovered(g, getRegU32(c, 4)),
                                      categoryTintReturn);
    }
    g_origInventoryMaterial(ram, c, rt);
}
void hookInventoryCategory(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == drakan_region::guestAddress(0x42b308u)) {
        RecompGuest g(rdram, c, rt);
        auto& mouse = module().menuMouseRw();
        const auto before = mouse.debug().categoryCaptures;
        mouse.captureInventoryCategory(g, getRegU32(c, 4));
        const auto& d = mouse.debug();
        if (d.categoryCaptures != before && (d.categoryCaptures <= 5 || d.categoryCaptures % 150 == 0))
            ilog("[in] inventory category=%d box=%.2f,%.2f..%.2f,%.2f capture=%u frame=%d\n", d.capturedCategory,
                 d.categoryLeft, d.categoryTop, d.categoryRight, d.categoryBottom, d.categoryCaptures,
                 module().frameNo());
    }
    g_origInventoryCategory(rdram, c, rt);
}
void hookInventoryGrid(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc != drakan_region::guestAddress(0x437170u)) {
        g_origInventoryGrid(rdram, c, rt);
        return;
    }
    RecompGuest g(rdram, c, rt);
    auto& mouse = module().menuMouseRw();
    mouse.captureInventoryGrid(g, getRegU32(c, 4));
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryViews))
        tabCaptureGrid(g, getRegU32(c, 4));
    const auto& d = mouse.debug();
    if (d.inventoryCaptures > 0 && (d.inventoryCaptures <= 3 || d.inventoryCaptures % 30 == 0))
        ilog("[in] inventory projected grid %.2f,%.2f -> %.2f,%.2f (GUI units, capture=%u frame=%d screen=%d)\n",
             d.gridLeft, d.gridTop, d.gridRight, d.gridBottom, d.inventoryCaptures, module().frameNo(),
             activeScreenId(rdram));
    g_origInventoryGrid(rdram, c, rt);
}
void hookInventorySelect(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    RecompGuest g(rdram, c, rt);
    auto& m = module();
    const bool entry = c->pc == drakan_region::guestAddress(0x33eaf8u);
    if (entry && drakan_region::supports(drakan_region::Feature::InventoryViews)) {
        const int target = tabSteerCell(g, getRegU32(c, 4));
        if (target >= 0) {
            ilog("[tab-screen] native selection old=%u target=%d\n", g.read32(getRegU32(c, 4) + 0x20), target);
            SET_GPR_U32(c, 5, static_cast<uint32_t>(target));
            g_origInventorySelect(rdram, c, rt);
            return;
        }
    }
    if (entry && m.menuActive() && m.frame().focused && !m.suspended()) {
        const int target = m.menuMouseRw().takeInventorySelection(g, getRegU32(c, 4));
        if (target >= 0) {
            ilog("[in] inventory mouse native selection controller=%x old=%u target=%d\n", getRegU32(c, 4),
                 g.read32(getRegU32(c, 4) + 0x20), target);
            SET_GPR_U32(c, 5, static_cast<uint32_t>(target));
        }
    }
    g_origInventorySelect(rdram, c, rt);
}

void installNativeInventoryInteractionHooks(PS2Runtime& rt) {
    using drakan_region::guestAddress;
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryContentMouse))
        installInventoryContentHooks(rt);
    const uint32_t grid = guestAddress(0x437170u), select = guestAddress(0x33eaf8u), category = guestAddress(0x42b308u),
                   border = guestAddress(0x2c8ff8u), material = guestAddress(0x42a4b0u);
    g_origInventoryGrid = rt.lookupFunction(grid);
    g_origInventoryCategory = rt.lookupFunction(category);
    g_origInventoryBorder = rt.lookupFunction(border);
    g_origInventoryMaterial = rt.lookupFunction(material);
    if (g_origInventoryBorder)
        rt.replaceFunction(border, &hookInventoryBorder);
    if (g_origInventoryMaterial)
        rt.replaceFunction(material, &hookInventoryMaterial);
    if (g_origInventoryCategory)
        rt.replaceFunction(category, &hookInventoryCategory);
    g_origInventorySelect = rt.lookupFunction(select);
    if (g_origInventoryGrid && g_origInventorySelect) {
        rt.replaceFunction(grid, &hookInventoryGrid);
        rt.replaceFunction(select, &hookInventorySelect);
    }
}

void hookPadInit(uint8_t*, R5900Context* c, PS2Runtime*) {
    ret(c, 1);
}
void hookPadPortOpen(uint8_t*, R5900Context* c, PS2Runtime*) {
    ret(c, 1);
}
void hookPadGetState(uint8_t*, R5900Context* c, PS2Runtime*) {
    ret(c, 6);
}
void hookPadSetMainMode(uint8_t*, R5900Context* c, PS2Runtime*) {
    ret(c, 1);
}
void hookPadSetActDirect(uint8_t*, R5900Context* c, PS2Runtime*) {
    ret(c, 1);
}

void hookQuickInventoryHasItems(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (g_quickInventorySample.weaponTap && getRegU32(c, 31) == drakan_region::guestAddress(0x23cb64u)) {
        if (!g_quickWeaponSelected) {
            g_quickWeaponSelected = true;
            RecompGuest g(rdram, c, rt);
            const uint32_t ctl = getRegU32(c, 4);
            const int cell = equippedQuickWeapon(g, ctl);
            if (cell >= 0 && uint32_t(cell) != g.read32(ctl + quickslot::kSelectedCell))
                tabInvokeSelector(rdram, c, rt, ctl, cell);
        }
        // Take the native empty-bar branch. It finds or toggles a weapon through normal item-use checks.
        g_quickInventorySample.weaponTap = 0;
        ret(c, 0);
        return;
    }
    g_origQuickInventoryHasItems(rdram, c, rt);
}

void installQuickInventoryHooks(PS2Runtime& rt) {
    const uint32_t hasItems = drakan_region::guestAddress(0x341388u);
    if (rt.hasFunction(hasItems) && rt.hasFunction(drakan_region::guestAddress(0x33eaf8u))) {
        g_origQuickInventoryHasItems = rt.lookupFunction(hasItems);
        rt.replaceFunction(hasItems, &hookQuickInventoryHasItems);
    }
}

void applyQuickInventoryPad(uint8_t pad[32], uint16_t bits) {
    pad[2] |= static_cast<uint8_t>(g_quickInventorySample.suppress >> 8);
    pad[3] |= static_cast<uint8_t>(g_quickInventorySample.suppress);
    pad[2] &= static_cast<uint8_t>(~(g_quickInventorySample.weaponTap >> 8));
    pad[3] &= static_cast<uint8_t>(~g_quickInventorySample.weaponTap);
    pad[2] &= static_cast<uint8_t>(~(bits >> 8));
    pad[3] &= static_cast<uint8_t>(~bits);
    if (g_quickBarStickOwned) {
        // One way to browse while the bar is held (issue #18): its L1 / R1 / D-pad steps and the Attack / Crouch
        // confirms do not reach the game, only the right stick's steps; the release commits.
        pad[2] |= static_cast<uint8_t>(g_quickBarMask >> 8);
        pad[3] |= static_cast<uint8_t>(g_quickBarMask);
        pad[2] &= static_cast<uint8_t>(~(g_quickBarStep >> 8));
        pad[3] &= static_cast<uint8_t>(~g_quickBarStep);
        pad[4] = pad[5] = 0x80; // the right stick steps the bar: Rynn does not turn and the view stays put
    }
    // Quick-slot keys: the scheme's Quick Inventory / Attack buttons, first released then pressed (active low).
    const QuickSlotDriver::Overlay quick = g_quickSlots.overlay();
    pad[2] |= static_cast<uint8_t>(quick.up >> 8);
    pad[3] |= static_cast<uint8_t>(quick.up);
    pad[2] &= static_cast<uint8_t>(~(quick.down >> 8));
    pad[3] &= static_cast<uint8_t>(~quick.down);
    static uint16_t last = 0;
    if (bits != last && drakan_cfg::diagnosticValue("DRAKAN_COMBAT_CALL_TRACE"))
        ilog("[quick-inventory] frame=%d native pad overlay %04x -> %04x\n", module().frameNo(), last, bits);
    last = bits;
}

void hookPadRead(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    const uint32_t port = getRegU32(c, 4), slot = getRegU32(c, 5), buf = getRegU32(c, 6);
    uint8_t s[32];
    if (!fillPadSample(static_cast<int>(port), static_cast<int>(slot), s)) {
        ret(c, 0);
        return;
    }
    if (port == 0)
        drakan_input_flow::skipMemoryCardWarning(s, g_t0);
    if (port == 0 && g_tapPad) {
        s[2] &= static_cast<uint8_t>(~((g_tapPad >> 8) & 0xff));
        s[3] &= static_cast<uint8_t>(~(g_tapPad & 0xff));
    }
    if (port == 0) {
        RecompGuest guest(rdram, c, rt);
        applyQuickInventoryPad(s, drakanQuickInventoryCommandButtons(guest));
    }
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    // A multiplayer match launched from the title menu skips the New Game intro cut scene with START taps until the
    // match level is loaded (drakan_netplay::launchTaps, docs/reference/netcode.md "Multiplayer menu").
    // The taps: during the intro movie screen (0x1d), then, once the cut scene level behind it has been playing for 6
    // s, START to skip it. A START tap earlier (during the loading screens around the movie) opened the pause menu
    // instead, the next tap closed it again, and the intro never ended: a 120 s load timeout in the two-instance run
    // when the taps ran all the time. Without any tap the cut scene never ends by itself (also 120 s).
    static bool movieWas = false;
    static std::chrono::steady_clock::time_point movieEnded;
    const bool launching = port == 0 && drakan_netplay::launchTaps();
    const auto nowTp = std::chrono::steady_clock::now();
    if (!launching)
        movieWas = false;
    else if (g_lastScreen == 0x1d) {
        movieWas = true;
        movieEnded = nowTp;
    }
    if (launching &&
        (g_lastScreen == 0x1d || (movieWas && g_lastScreen == -1 && nowTp - movieEnded > std::chrono::seconds(6)))) {
        const long t = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(nowTp - g_t0).count());
        if ((t % 500) < 150) {
            s[2] &= static_cast<uint8_t>(~(0x08u)); // START
            s[3] &= static_cast<uint8_t>(~(0x40u)); // CROSS
        }
    }
#endif
    // With DRAKAN_INPUT_AUTOSTART the taps only serve menus and cut scenes: in free gameplay Start would open the pause
    // menu (and Cross jump), which keeps resetting the "under control" count in levels that run below ~60 FPS.
    if (port == 0 && g_autoPressMs > 0 && !(g_autoStart && (g_steady || g_playRun > 0))) {
        const long t = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_t0).count());
        if (t > 3000 && (g_autoPressUntil <= 0 || t < g_autoPressUntil) && (t % g_autoPressMs) < 150) {
            if (!std::getenv("DRAKAN_AUTOPRESS_NOSTART"))
                s[2] &= static_cast<uint8_t>(~(0x08u)); // START (0x800 active low -> bit 3 of the high byte)
            s[3] &= static_cast<uint8_t>(~(0x40u));     // CROSS 0x40
        }
    }
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    if (port == 0)
        drakan_intro_movie::padTick(s, module().frame().keyPressed[0x01]);
#endif
    std::memcpy(rdram + (buf & 0x1FFFFFFFu & (PS2_RAM_SIZE - 1)), s, 32);
    ret(c, 32);
}

void dumpState(RecompGuest& g, const char* label) {
    const uint32_t player = g_player.load();
    ilog("[in-dump %s] frame=%d player=0x%x\n", label, module().frameNo(), player);
    if (!player)
        return;
    const uint32_t heading = g.read32(player + 0x80);
    ilog("  player+0x00:");
    for (int i = 0; i < 64; ++i) {
        if (i % 8 == 0 && i)
            ilog("\n  player+0x%02x:", i * 4);
        ilog(" %08x", g.read32(player + i * 4));
    }
    ilog("\n  heading=0x%x", heading);
    if (heading)
        for (int i = 0; i < 48; ++i) {
            if (i % 8 == 0)
                ilog("\n  h+0x%02x:", i * 4);
            ilog(" %8.4f", g.readF(heading + i * 4));
        }
    {
        const uint32_t o = drakan_layout::kOptions; // options object (docs/reference/input.md 3.2)
        ilog("  options: invertY(+0x64)=%u look-sens(+0x78)=%.3f scheme(+0x2e8)=%u stickCfg(+0x7c..)= %d %d %d %d\n",
             g.read32(o + 0x64), g.readF(o + 0x78), g.read32(o + 0x2e8), static_cast<int>(g.read32(o + 0x7c)),
             static_cast<int>(g.read32(o + 0x80)), static_cast<int>(g.read32(o + 0x84)),
             static_cast<int>(g.read32(o + 0x88)));
    }
    const uint32_t ctx = g.read32(drakan_layout::kEngineContextPtr);
    const uint32_t camH = ctx ? g.read32(ctx + drakan_layout::engine::kCameraActor) : 0;
    const uint32_t inner = camH ? g.read32(camH + 0xfc) : 0;
    const uint32_t cam = inner ? g.read32(inner + 0x10) : 0;
    ilog("\n  cam=0x%x", cam);
    if (cam)
        ilog(" pitch84=%.4f yaw90=%.4f 94=%.4f 98=%.4f rate9c=%.4f a0=%.4f a4=%.4f flags48=%08x", g.readF(cam + 0x84),
             g.readF(cam + 0x90), g.readF(cam + 0x94), g.readF(cam + 0x98), g.readF(cam + 0x9c), g.readF(cam + 0xa0),
             g.readF(cam + 0xa4), g.read32(cam + 0x48));
    ilog("\n  turnUpVec(0x4e8c48)= %08x %08x %08x %08x\n", g.read32(0x4e8c48), g.read32(0x4e8c4c), g.read32(0x4e8c50),
         g.read32(0x4e8c54));
}

// QUICK1..QUICK9 (default keys 1..5): the Nth item of the native quick inventory, used / equipped through the bar
// (input/QuickSlots.h). EE thread, before the game samples the pad; the overlay is applied in hookPadRead.
void quickSlotsTick(RecompGuest& g, int scr, bool gameplay) {
    InputModule& m = module();
    const FrameInput& f = m.frame();
    int slot = quickSlotPressed(m.config(), f);
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    if (!slot && drakan_arena::takeQuickSlot())
        slot = 1;
#endif
    const bool allowed = gameplay && scr < 0 && !m.suspended() && f.focused && !m.controlledDragon(g) &&
                         !invHostView() && g_invViewRequest == drakan_views::View::None;
    bool fromBar = false;
    if (g_origQuickInventoryHasItems) {
        namespace q = quickslot;
        const bool canUsePad = allowed && !slot && m.config().gamepadEnabled && f.gamepad.connected &&
                               g_quickSlots.phase() == QuickSlotDriver::Phase::Idle;
        const uint32_t player = canUsePad ? quickSlotPlayer(g, drakan_region::guestAddress(quickslot::kContextPtr)) : 0;
        const uint32_t ctl = player ? player + q::kController : 0;
        const uint16_t binding = ctl ? nativePadButton(g, m.config().addrPadMgr, q::kCmdQuickInventory) : 0;
        const bool barShown = ctl && g.read32(ctl + q::kBarShown);
        const bool canStart = ctl && !barShown && (g.read32(ctl + q::kListCount) || g.read32(ctl + q::kListDirty));
        g_quickInventorySample = g_quickInventoryGesture.update(f.gamepad.buttons, binding, f.frameSeconds, canStart);
        g_quickWeaponSelected = false;
        if (g_quickInventorySample.holdStarted) {
            g_heldQuickInventoryCtl = ctl;
            g_heldQuickInventoryIndex = g.read32(ctl + q::kListIndex);
        }
        g_quickBarStickOwned = m.config().padQuickBarStick && g_quickInventoryGesture.holding() && barShown &&
                               ctl == g_heldQuickInventoryCtl;
        g_quickBarStep = g_quickBarStick.update(g_quickBarStickOwned, f.gamepad.rx, f.frameSeconds);
        g_quickBarMask = 0;
        if (g_quickBarStickOwned) {
            const uint32_t padMgr = m.config().addrPadMgr;
            g_quickBarMask = static_cast<uint16_t>((Pad::LEFT | Pad::RIGHT | Pad::L1 | Pad::R1 |
                                                    nativePadButton(g, padMgr, q::kCmdAttack) |
                                                    nativePadButton(g, padMgr, q::kCmdCrouch)) &
                                                   ~binding);
        }
        if (g_quickInventorySample.holdReleased && barShown && ctl == g_heldQuickInventoryCtl) {
            const auto items = nativeQuickList(g, ctl);
            const uint32_t index = g.read32(ctl + q::kListIndex);
            if (m.config().padQuickBarStick) {
                // Release = commit: the highlighted item is used whatever it is (a drawn weapon is put away, a
                // consumable drunk), and the bar closes even when nothing could be used.
                fromBar = true;
                slot = index < items.size() && items[index] >= 0 ? int(index) + 1 : 0;
            } else {
                const uint32_t start = g_heldQuickInventoryIndex < items.size() ? g_heldQuickInventoryIndex : 0;
                if (index != start && index < items.size() && quickSlotIsWeapon(g, ctl, items[index]))
                    slot = int(index) + 1;
            }
        }
    }
    std::string log;
    g_quickSlots.tick(g, slot, allowed, m.config().addrPadMgr, &log, fromBar);
    if (slot && !allowed)
        log += "[quick-slot] slot " + std::to_string(slot) + ": not in free gameplay\n";
    if (!log.empty())
        ilog("[in] frame %d %s", m.frameNo(), log.c_str());
}

// The mounted dragon's target lock (drakan_input::DragonLockWatch decides; docs/reference/input.md "Target lock on
// Arokh"). The native lock search 0x45f568 keeps a locked target while it is within the class's lock range and screen
// box but never tests its line of sight again; the owner wants it released once the target is out of sight, and on
// every mount and dismount. The release is the game's own unlock, 0x45ef50(data, 0, 0) (clears +0x90 bits 0x4000 /
// 0x80000, the target slot +0x4da and camera flag 0x10000), posted to a guest thread because it frees memory under a
// semaphore.
namespace dragon_lock {
constexpr uint32_t kSetTargetLock = 0x45ef50u, kSightRay = 0x372b70u;
constexpr uint32_t kAcquireTarget = 0x45f2f8u, kSearchFailedReturn = 0x4601a0u, kNoCandidateReturn = 0x27efacu;
constexpr uint32_t kRetainTargetRef = 0x168388u, kReleaseTargetRef = 0x168040u;
constexpr uint32_t kCheckTarget = 0x460238u, kGroundObject = 0x10011u, kGroundObjectHp = 4;
PS2Runtime::RecompiledFunction originalCheckTarget = nullptr;
PS2Runtime::RecompiledFunction originalSetTargetLock = nullptr;
constexpr uint32_t kFilterBegin = 0x127988u, kFilterFlag = 0x1278a8u, kFilterClass = 0x127a48u, kFilterEnd = 0x1277f8u;
constexpr uint32_t kCtxCollision = 0x348u, kCollisionFilter = 0x578u, kCtxRegistry = 0x7cu, kCtxRegistryCount = 0x84u;
constexpr uint32_t kFlags = 0x90u, kLocked = 0x4000u, kTargetSlot = 0x4dau, kHandleProps = 0x54u;
constexpr uint32_t kRangeProperty = 0xa2u; // x 2048 = the lock search's range (0x27ef30 -> 0x45f568)
constexpr uint32_t kObjectCell = 0x7cu, kObjectSphere = 0xe8u; // the target's cell, its bounding-sphere centre
drakan_input::DragonLockWatch g_watch;
std::atomic<bool> g_loaded{false}; // a level load or save restore finished: the next sample starts the mount window
uint32_t g_dragonHandle = 0, g_dragonData = 0; // the dragon last controlled (watched after a dismount)
uint32_t g_riftLockData = 0;
bool g_trace = [] {
    const char* e = drakan_cfg::diagnosticValue("DRAKAN_DRAGON_LOCK_TRACE");
    return e && *e && *e != '0';
}();

bool guestPtr(uint32_t a, uint32_t bytes = 4) {
    const uint32_t p = a & 0x1fffffffu;
    return p >= 0x100000u && p < drakan_input::kGuestRamEnd && bytes <= drakan_input::kGuestRamEnd - p;
}

bool isIndestructibleScenery(const uint8_t* ram, uint32_t target) {
    const uint16_t index = guest::readHeap16(ram, target + world::handle::kResIndex);
    const uint32_t ctx = guest::read32(ram, drakan_layout::kEngineContextPtr);
    const uint32_t db = guest::readHeap32(ram, ctx + world::ctx::kResourceDb);
    const uint32_t table = guest::readHeap32(ram, db + world::resdb::kRecordTable);
    if (!table || index == 0xffff || index > guest::readHeap32(ram, db + world::resdb::kRecordCount))
        return false;
    const uint32_t record = table + index * world::resdb::kRecordSize;
    if (guest::readHeap32(ram, record + world::resdb::kRecClass) != kGroundObject)
        return false;
    const uint32_t inner = guest::readHeap32(ram, target + world::handle::kInner);
    const uint32_t data = guest::readHeap32(ram, inner + world::handle::kInnerData);
    // Ground Objects with no health are scenery. The native hit handler ignores them.
    return guestPtr(data, kGroundObjectHp + 4) &&
           static_cast<int32_t>(guest::readHeap32(ram, data + kGroundObjectHp)) <= 0;
}

void checkTarget(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kCheckTarget && drakan_game::current() == drakan_game::Game::Ootf &&
        isIndestructibleScenery(ram, GPR_U32(c, 5))) {
        SET_GPR_U64(c, 2, 0);
        c->pc = GPR_U32(c, 31);
        return;
    }
    originalCheckTarget(ram, c, rt);
}

// Ray flags of 0x372b70 / 0x375a80: bit 1 skips the terrain cells (cell type 2, 0x374ed0). The lock search passes 2, so
// its sight test sees objects only and a creature behind a rock wall of terrain stays "visible"; this test passes 0.
uint32_t g_rayFlags = [] {
    const char* e = std::getenv("DRAKAN_DRAGON_LOCK_RAYFLAGS");
    return e && *e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 0)) : 0u;
}();

// The renderer's own visibility: the view layer (0x4dad58 +0x8c, refiled every frame behind the camera) lists the
// terrain layers it can see (layer record +0x70 u16 list, +0x78 count; records at ctx+0x31c: +8 base, 0x164 stride,
// +0x10 count). A target whose layer (+0x7c) is not on that list is in another cave or room. 1 / 0 / -1 unknown.
constexpr uint32_t kViewState = 0x4dad58u, kCtxLayers = 0x31cu, kLayerStride = 0x164u;
int layerVisible(RecompGuest& g, uint32_t ctx, uint32_t target) {
    const uint32_t layers = g.read32(ctx + kCtxLayers);
    if (!guestPtr(layers, 0x14))
        return -1;
    const uint32_t base = g.read32(layers + 8), count = g.read32(layers + 0x10);
    const uint32_t view = g.read32(drakan_region::guestAddress(kViewState) + 0x8cu),
                   layer = g.read32(target + kObjectCell);
    if (view >= count || layer >= count || !guestPtr(base, count * kLayerStride))
        return -1;
    if (view == layer)
        return 1;
    const uint32_t record = base + view * kLayerStride;
    const uint32_t list = g.read32(record + 0x70), n = g.read32(record + 0x78);
    if (n > 4096 || !guestPtr(list, n * 2))
        return -1;
    for (uint32_t i = 0; i < n; ++i)
        if (g.read16(list + 2 * i) == layer)
            return 1;
    return 0;
}

// 1 visible, 0 hidden, -1 unknown. Within the visible layers, the lock search's candidate test with the terrain
// included: its filter (bit 8, class 0x100d8), the ray from the target's sphere centre in its layer to the camera,
// then the filter reset.
int rayVisible(RecompGuest& g, uint32_t ctx, uint32_t target) {
    using drakan_region::guestAddress;
    const uint32_t collision = g.read32(ctx + kCtxCollision), camera = g.read32(ctx + 0x4b4u);
    const uint32_t cell = g.read32(target + kObjectCell);
    if (!guestPtr(collision, kCollisionFilter + 4) || !guestPtr(camera, 0x20) || cell == 0xffffffffu)
        return -1;
    const uint32_t filter = collision + kCollisionFilter;
    if (!g.tryCall(GuestCall(guestAddress(kFilterBegin)).arg(filter).arg(0)) ||
        !g.tryCall(GuestCall(guestAddress(kFilterFlag)).arg(filter).arg(8).arg(1)) ||
        !g.tryCall(GuestCall(guestAddress(kFilterClass)).arg(filter).arg(0x100d8u).arg(0))) {
        (void)g.tryCall(GuestCall(guestAddress(kFilterEnd)).arg(filter));
        return -1;
    }
    // f12 = the cone's minimum cosine: -2 accepts every direction, so the direction argument only has to be finite.
    const auto clear = g.tryCall(GuestCall(guestAddress(kSightRay))
                                     .argf(-2.0f)
                                     .arg(0)
                                     .arg(cell)
                                     .arg(target + kObjectSphere)
                                     .arg(camera + 0x14u)
                                     .arg(camera + 0x14u)
                                     .arg(g_rayFlags));
    (void)g.tryCall(GuestCall(guestAddress(kFilterEnd)).arg(filter));
    return clear ? (*clear ? 1 : 0) : -1;
}

int targetVisible(RecompGuest& g, const uint8_t* ram, uint32_t ctx, uint32_t target) {
    const int layer = layerVisible(g, ctx, target);
    if (layer == 0) {
        if constexpr (!drakan_region::build().identityAddresses)
            return 0;
        const auto heads = drakan_rift_boss::targetableHeads(ram);
        if (std::ranges::find(heads, target) == heads.end())
            return 0;
    }
    const int ray = rayVisible(g, ctx, target);
    return ray >= 0 ? ray : layer;
}

void setTargetLock(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc != kSetTargetLock) {
        originalSetTargetLock(ram, c, rt);
        return;
    }
    const uint32_t caller = getRegU32(c, 31), data = getRegU32(c, 4);
    const bool retry = caller == kSearchFailedReturn || caller == kNoCandidateReturn;
    const bool requested = getRegU32(c, 5) != 0;
    if (requested || (retry && data == g_riftLockData)) {
        const auto heads = drakan_rift_boss::targetableHeads(ram);
        if (std::ranges::any_of(heads, [](uint32_t head) { return head != 0; })) {
            RecompGuest g(ram, c, rt);
            const uint32_t ctx = g.read32(drakan_layout::kEngineContextPtr);
            const uint32_t dragon = g.read32(ctx + drakan_layout::engine::kControlledActor);
            const auto from = guest::read<world::Vec3>(ram, dragon + world::handle::kPos);
            const float forwardX = -g.readF(dragon + 0x28), forwardZ = -g.readF(dragon + 0x40);
            const float forwardLength = std::hypot(forwardX, forwardZ);
            uint32_t best = 0;
            float bestAlignment = 0.6f;
            for (const uint32_t head : heads) {
                if (!head)
                    continue;
                const auto aim = guest::read<world::Vec3>(ram, head + kObjectSphere);
                const float dx = aim.x - from.x, dz = aim.z - from.z;
                const float distance = std::hypot(dx, dz);
                if (distance < 1.f || distance > 24000.f || std::abs(aim.y - from.y) > 12000.f || forwardLength < 0.01f)
                    continue;
                const float alignment = (forwardX * dx + forwardZ * dz) / (forwardLength * distance);
                if (alignment > bestAlignment && rayVisible(g, ctx, head) == 1) {
                    bestAlignment = alignment;
                    best = head;
                }
            }
            const uint16_t oldTarget = g.read16(data + kTargetSlot);
            const uint16_t bestRef = best ? g.read16(best + world::handle::kSelfRef) : 0;
            if (bestRef && oldTarget != bestRef) {
                const auto ref = g.tryCall(GuestCall(kRetainTargetRef).arg(ctx + kCtxRegistry).arg(best));
                if (!ref || *ref != bestRef)
                    best = 0;
                else {
                    if (oldTarget)
                        g.tryCall(GuestCall(kReleaseTargetRef).arg(ctx + kCtxRegistry).arg(oldTarget));
                    guest::write16(ram, data + kTargetSlot, bestRef);
                }
            }
            if (best && bestRef) {
                // The normal search sets the active ref before queuing the selected actor for the reticle.
                g.write32(data + kFlags, (g.read32(data + kFlags) | kLocked) & ~0x10000u);
                const uint32_t camera = g.read32(ctx + drakan_layout::engine::kCameraActor);
                const uint32_t inner = guest::readHeap32(ram, camera + world::handle::kInner);
                const uint32_t cameraData = guest::readHeap32(ram, inner + world::handle::kInnerData);
                if (guestPtr(cameraData, 0x4c))
                    g.write32(cameraData + 0x48, g.read32(cameraData + 0x48) | 0x10000u);
                g_riftLockData = data;
                if (g_trace && oldTarget != bestRef)
                    ilog("[dragon-lock] Rift head acquired: %x\n", best);
                if (oldTarget == bestRef) {
                    c->pc = caller;
                    return;
                }
                SET_GPR_U32(c, 5, best);
                SET_GPR_U32(c, 6, 0);
                c->pc = kAcquireTarget;
                return;
            }
        }
    }
    if (data == g_riftLockData)
        g_riftLockData = 0;
    originalSetTargetLock(ram, c, rt);
}

void tick(RecompGuest& g, const uint8_t* ram, bool dragon, bool play) {
    using drakan_region::guestAddress;
    const uint32_t ctx = g.read32(guestAddress(drakan_layout::kEngineContextPtr));
    if (!guestPtr(ctx, 0x4c0))
        return;
    const uint32_t controlled = g.read32(ctx + 0x4b0u);
    const auto dataOf = [&](uint32_t handle) {
        const uint32_t inner = guestPtr(handle, 0x100) ? g.read32(handle + 0xfcu) : 0;
        return guestPtr(inner, 0x14) ? g.read32(inner + 0x10u) : 0u;
    };
    if (dragon) {
        g_dragonHandle = controlled;
        g_dragonData = dataOf(controlled);
    } else if (g_dragonData && dataOf(g_dragonHandle) != g_dragonData) {
        g_dragonHandle = g_dragonData = 0; // the level was rebuilt
    }
    if (g_loaded.exchange(false))
        g_watch.reset(); // a save keeps the lock (quick load in the locked state): start unlocked after a load
    const uint32_t data = g_dragonData;
    drakan_input::DragonLockSample s;
    s.dragonControlled = dragon;
    s.play = play && !g.read32(guestAddress(0x4fbafcu));
    s.dt = g.readF(ctx + 0x24u); // the world tick's seconds
    s.locked = guestPtr(data, 0x600) && (g.read32(data + kFlags) & kLocked);
    if (s.locked && dragon && s.play) {
        const uint32_t slot = g.read16(data + kTargetSlot), table = g.read32(ctx + kCtxRegistry);
        const uint32_t target = slot && slot <= g.read32(ctx + kCtxRegistryCount) + 1 && guestPtr(table, slot * 8)
                                    ? g.read32(table + (slot - 1) * 8)
                                    : 0u;
        if (guestPtr(target, 0x100)) {
            float d2 = 0.0f;
            for (uint32_t i = 0; i < 3; ++i) {
                const float v = g.readF(target + kObjectSphere + 4 * i) - g.readF(controlled + 0x14u + 4 * i);
                d2 += v * v;
            }
            s.distance = std::isfinite(d2) ? std::sqrt(d2) : -1.0f;
            const uint32_t props = g.read32(controlled + kHandleProps);
            const uint32_t values = guestPtr(props, 8) ? g.read32(props + 4) : 0u;
            if (guestPtr(values, (kRangeProperty + 1) * 4)) {
                const float r = g.readF(values + kRangeProperty * 4) * 2048.0f;
                s.range = std::isfinite(r) ? r : 0.0f;
            }
            s.visible = targetVisible(g, ram, ctx, target);
        }
    }
    const auto release = g_watch.step(s);
    if (g_trace && s.locked)
        ilog("[dragon-lock] dragon=%d play=%d dist=%.0f range=%.0f visible=%d hidden=%.2f\n", dragon ? 1 : 0,
             s.play ? 1 : 0, static_cast<double>(s.distance), static_cast<double>(s.range), s.visible,
             static_cast<double>(g_watch.hiddenSeconds()));
    if (release == drakan_input::DragonLockRelease::None)
        return;
    const bool posted = g.post(GuestCall(guestAddress(kSetTargetLock)).arg(data).arg(0).arg(0));
    ilog("[dragon] lock released: %s (dragon data %x, distance %.0f, range %.0f%s)\n",
         drakan_input::dragonLockReleaseName(release), data, static_cast<double>(s.distance),
         static_cast<double>(s.range), posted ? "" : ", the unlock call was refused");
}
void install(PS2Runtime& rt) {
    if constexpr (drakan_region::build().identityAddresses) {
        originalCheckTarget = rt.lookupFunction(kCheckTarget);
        if (originalCheckTarget)
            rt.replaceFunction(kCheckTarget, &checkTarget);
        originalSetTargetLock = rt.lookupFunction(kSetTargetLock);
        if (originalSetTargetLock && rt.hasFunction(kAcquireTarget))
            rt.replaceFunction(kSetTargetLock, &setTargetLock);
    }
    const auto loaded = [](const drakan_lifecycle::Event&) {
        g_loaded = true;
        g_riftLockData = 0;
    };
    drakan_lifecycle::subscribe(drakan_lifecycle::Kind::AfterLevelLoad, loaded);
    drakan_lifecycle::subscribe(drakan_lifecycle::Kind::AfterSaveRestore, loaded);
}
} // namespace dragon_lock

bool inputGameplay(RecompGuest& guest, uint8_t* ram, int upcoming) {
    const drakan_input_flow::Reader flow({ram, PS2_RAM_SIZE});
    // A mode-1/6 camera also exists during the opening scripted walk. On foot,
    // native look callbacks prove control; mounted controllers need not call it.
    return flow.gameplay() &&
           ((g_lookFrame.load() > 0 && upcoming - g_lookFrame.load() <= 3) || module().controlledDragon(guest));
}

void debugOpenShop(IGuest& g, R5900Context* c, bool ready) {
    static const char* shopList = std::getenv("DRAKAN_DEBUG_OPEN_SHOP");
    const int shopRequest = shopList && *shopList ? std::atoi(shopList) : 0;
    if (shopRequest > 0 && ready && g.read32(guestAddress(0x4fbafcu)) == 0) {
        const int wanted = shopRequest;
        const char* next = std::strchr(shopList, ',');
        shopList = next ? next + 1 : nullptr;
        const auto ok = [](uint32_t a) { return a >= 0x100000u && a < PS2_RAM_SIZE - 0x100u && (a & 3u) == 0; };
        const uint32_t G = g.read32(guestAddress(drakan_layout::kEngineContextPtr)),
                       base = ok(G) ? g.read32(G + 0x7c) : 0, db = ok(G) ? g.read32(G + 0x320) : 0;
        const uint32_t handles = ok(G) ? std::min<uint32_t>(g.read32(G + 0x84) + 1, 8192) : 0;
        uint32_t chosen = 0;
        int found = 0;
        for (uint32_t h = 1; ok(base) && ok(db) && h <= handles; ++h) {
            const uint32_t e = g.read32(base + (h - 1) * 8);
            const uint32_t idx = ok(e) ? g.read16(e + 0x10) : 0xffffu;
            if (idx == 0xffffu || idx > g.read32(db + 0x10) || g.read32(g.read32(db + 8) + idx * 0x24 + 8) != 0x100acu)
                continue;
            const uint32_t holder = g.read32(e + 0xfc), obj = ok(holder) ? g.read32(holder + 0x10) : 0;
            if (!ok(obj) || g.read32(obj + 0x48) != e)
                continue;
            ++found;
            ilog("[in] debug shop %d: handle=%u entity=%x shop=%x stock=%u npc=%u enabled=%u\n", found, h, e, obj,
                 g.read32(obj + 0x1c), g.read16(obj + 0x44), g.read32(obj + 4));
            if (found == wanted)
                chosen = obj;
        }
        if (chosen) {
            ilog("[in] debug shop: opening shop %d (%x)\n", wanted, chosen);
            SET_GPR_U32(c, 4, 0);
            SET_GPR_U32(c, 5, chosen);
            c->pc = guestAddress(0x33be50u); // returns to PadMgr_Update's caller
        } else
            ilog("[in] debug shop: %d shop(s) in this level, none opened\n", found);
    }
}

void hookPadMgrUpdate(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    // Settings overlay open: hold the game at this frame boundary (nothing is mid-frame). The host thread keeps
    // presenting the last image plus the overlay; the frame that was about to start runs normally after the menu
    // closes.
    if (drakan_pause::holdRequested()) {
        while (drakan_pause::holdRequested() && !rt->isStopRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // A feedback sound of the host-drawn title / pause / Options / Save / Load screens: played as a guest invocation of
    // this thread (tabPlaySound); the thread then re-enters this hook from its entry, with the request taken.
    menuSoundBoundary(rdram, c, rt);
    if (g_skipBits & 4) {
        static int n = 0;
        if (++n % 100 == 0)
            ilog("[in-bare] t=%.2f frames=%d\n", nowS(), n);
        g_origPadMgrUpdate(rdram, c, rt);
        return;
    }
    InputModule& m = module();
    const int upcoming = m.frameNo() + 1;
    RecompGuest actorGuest(rdram, c, rt);
    g_dragon = m.controlledDragon(actorGuest);
    // Normal dragon control does not call Camera_UpdateLook every frame:
    // controllers A/B only call it in camera mode 6 (on-foot C calls it
    // regularly). Do not let a stale on-foot look switch flight to menus.
    bool gameplay = inputGameplay(actorGuest, rdram, upcoming);
    const int scr = activeScreenId(rdram);
    drakan_menus::tick(rdram, c, rt);
    if (scr != g_lastScreen) {
        // The first loading screen (29) after the title is the level behind the intro cut scene: from then on a
        // cut scene level (Level 6 Transition to Desert) plays out untouched instead of being skipped by the taps.
        if (g_autoPressStopAfterLoad && g_lastScreen == 29 && scr != 29)
            g_autoPressMs = 0;
        // A campaign start (Order of the Flame, DRAKAN_GAME=d1) has no loading screen 29: the title (8) goes through
        // the new-game screens to the world (-1). Stop at the first world after the title so its opening scene plays
        // out.
        if (scr == 8)
            g_autoPressSawTitle = true;
        if (g_autoPressStopAfterLoad && g_autoPressSawTitle && scr == -1)
            g_autoPressMs = 0;
        ilog("[in] t=%.2f frame %d: gui screen %d -> %d (gameplay=%d)\n", nowS(), upcoming, g_lastScreen, scr,
             gameplay ? 1 : 0);
        // The pause menu's Quit asks for confirmation in box screen 1; "Yes" returns to the title menu (8), "No" back
        // to the pause menu. The PC port closes the game instead (drakan.ini [general] quit_exits = 0 keeps the
        // original "back to the title").
        // The modern pause menu's "Quit to Title" answers the same box Yes and wants the title: suppressed once.
        const bool toTitle = g_lastScreen == 1 && g_pauseQuitToTitle.exchange(false) &&
                             std::chrono::steady_clock::now() - g_pauseQuitToTitleAt < std::chrono::seconds(30);
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
        // Confirmed manual Quit to Title ends the listen server too. Automated results/loss returns keep their
        // session/error until the title lobby consumes it; Cancel and opening the pause menu never leave.
        if (drakan_netplay::policy::leaveAfterTitle(g_lastScreen, scr, drakan_netplay::returnToTitleRequested()))
            drakan_netplay::leave();
#endif
        if (g_lastScreen == 1 && scr == 8 && toTitle)
            ilog("[in] Quit to Title (modern pause menu): the title menu stays\n");
        drakan_menus::nativePauseQuitTick(*rt, scr, toTitle);
        g_lastScreen = scr;
    }
    // A GUI screen is open (message / info box with OK, pause menu, inventory ...): even while the camera still runs,
    // the keyboard and mouse must drive the menu layer (Enter / click = Cross) and the cursor is released.
    if (scr >= 0 && g_menuForce < 0 && !g_noScreenLayer)
        gameplay = false;
    if (g_menuForce >= 0)
        gameplay = g_menuForce == 0;
    g_playRun = gameplay ? g_playRun + 1 : 0;
    m.setPlayRun((g_autoStart && !g_steady) ? 0 : g_playRun);
    m.setActiveScreen(scr);
    uint32_t scripted = 0;
    std::memcpy(&scripted, rdram + drakan_region::guestAddress(0x4fbafcu), 4);
    drakan_pause::tickInput(m, scr, gameplay, scripted != 0);
    autoTitleTick(scr, gameplay);
    // On foot the camera-look hook proves control; mounted on Arokh (Ravenshold starts in flight) it is not called,
    // so a long uninterrupted gameplay run counts as well.
    if (g_autoStart && !g_steady && drakan_input_flow::autostartReady(g_lookCalls.load(), g_playRun)) {
        g_steady = true;
        ilog("[in] autostart: player under control at frame %d\n", upcoming);
    }
    m.setMenuActive(!gameplay);
    m.setMenuContext(isMenuScreen(scr));
    if (g_hookLog > 0 && gameplay == g_wasMenu) {
        ilog("\n[in] t=%.2f frame %d: %s mode\n", nowS(), upcoming, gameplay ? "gameplay" : "menu");
        --g_hookLog;
    }
    g_wasMenu = !gameplay;
#if defined(PS2X_HAVE_DRAKAN_INPUT)
    if (m.scripted())
        drakanInputSetScriptClientSize(); // headless scripts have no HostInput::poll
#endif
    // Mouse motion is windowed on the refresh grid the engine tick is snapped to (drakan_frame_rate.h).
    const auto beat = drakan_present_clock::g_guestHeartbeat.fetch_add(1, std::memory_order_relaxed);
    if (static const long freezeAt =
            [] {
                const char* v = std::getenv("DRAKAN_TEST_FREEZE_AT"); // test aid: block the guest thread for 12 s once
                return v ? std::atol(v) : 0L;
            }();
        freezeAt && static_cast<long>(beat) == freezeAt)
        std::this_thread::sleep_for(std::chrono::seconds(12));
    m.setSampleRefresh(drakan_present_clock::lockedRefreshSeconds());
    if (!(g_skipBits & 16))
        beginFrame();
    drakanPublishLiveInput(rdram, scr, gameplay, g_playRun);
    RecompGuest g(rdram, c, rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::DebugMenu))
        drakan_debug_menu::beforePadMgr(g, m, drakan_settings_host::isOpen());
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    drakan_ghost::beforePadMgr(g, m);
    drakan_netplay::beforePadMgr(rdram);
    drakan_coop::beforePadMgr(g, rdram);
    drakan_pvp::beforePadMgr(g, rdram);
    drakan_arena::beforePadMgr(g, rdram);
    drakan_playtest::beforePadMgr(g, rdram);
    if (drakan_arena::takeUseTap())
        m.injectPadTap(Pad::L1, 2);
    drakan_crystals::beforePadMgr(g, rdram, gameplay);
    drakan_dragon_breath::beforePadMgr(g, rdram, gameplay);
#endif
    drakan_alwarren_flames::beforePadMgr(g, rdram, gameplay);
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryViews))
        inventoryViewsTick(g, scr, gameplay);
    if constexpr (drakan_region::supports(drakan_region::Feature::QuickSlots))
        quickSlotsTick(g, scr, gameplay);
    pauseTick(rdram, g);
    menuScreensTick(rdram, c, rt, g); // the modern title / Save / Load screens (after the pause: input mode)
    quickSaveTick(rdram, c, rt, g, scr, gameplay);
    if (!(g_skipBits & 8)) {
        if constexpr (drakan_region::supports(drakan_region::Feature::DragonTargetLock))
            dragon_lock::tick(g, rdram, g_dragon.load(), gameplay);
        beforePadMgrUpdate(g, g_dragon.load(), drakan_game::current() == drakan_game::Game::Ootf);
        updateBowAim(g);
    }
    drakan_parry_audit::frame = upcoming;
    g_origPadMgrUpdate(rdram, c, rt);
    const auto breathCallbacks = (g_skipBits & 8) ? std::vector<GuestCall>{} : m.afterPadMgrUpdate(g);
    if constexpr (drakan_region::supports(drakan_region::Feature::DebugMenu))
        drakan_debug_menu::afterPadMgr(g);
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    drakan_world::sample(rdram, drakan_settings_host::isOpen());
#endif
    drakan_combat_audit::sample(g, m, ilog, upcoming, scr, g_dragon.load());
    { // inventory / map mouse: log section changes and the adapter's D-pad / click taps (verification aid)
        static int lastSec = -1, lastTaps = 0;
        const int sec = m.menuMouse().inventorySection();
        static unsigned clickLogs = 0;
        static int clickFrame = -1;
        if (sec >= 0 && (m.frame().mousePressed & MBTN_LEFT) && clickLogs < 32 && clickFrame != m.frameNo()) {
            ++clickLogs;
            clickFrame = m.frameNo();
            const auto& d = m.menuMouse().debug();
            const auto& v = d.clickView;
            ilog("[in] inventory click #%u frame=%d serial=%u cursor=%d,%d client=%d,%d view=%.2f,%.2f,%.2f,%.2f "
                 "valid=%d hud=%.6f page=%.6f GUI=%d,%d/%d,%d inside=%d inGui=%d hit=%d item=%d age=%u absolute=%d "
                 "selected=%d target=%d expectedGrid=%.2f,%.2f->%.2f,%.2f\n",
                 clickLogs, m.frameNo(), d.inventoryClickSerial, m.frame().cursorX, m.frame().cursorY,
                 m.frame().clientW, m.frame().clientH, v.x, v.y, v.w, v.h, v.valid ? 1 : 0, v.hudScaleX,
                 v.inventoryPageScaleX, d.gx, d.gy, d.clickW, d.clickH, d.clickSample.inside ? 1 : 0,
                 d.clickInGui ? 1 : 0, d.clickRawCell, d.clickItem, d.clickGridAge, d.clickAbsoluteGrid ? 1 : 0,
                 d.clickSelected, d.inventoryTarget, d.gridLeft, d.gridTop, d.gridRight, d.gridBottom);
        }
        if (sec != lastSec) {
            ilog("[in] inventory section %d -> %d\n", lastSec, sec);
            lastSec = sec;
        }
        const int taps = m.menuMouse().debug().taps + m.menuMouse().debug().presses;
        if (taps != lastTaps) {
            if (sec >= 0)
                ilog("[in] inventory mouse input (section %d, taps+presses=%d)\n", sec, taps);
            lastTaps = taps;
        }
    }
    if (g_debugKeys &&
        m.frame().keyPressed[0x43]) { // F9 (DRAKAN_INPUT_DEBUGKEYS=1): whole guest RAM -> <DRAKAN_SHOT_DIR>/ram_<n>.ram
                                      // (reverse engineering: diff before / after a UI action)
        static int n = 0;
        const char* dir = std::getenv("DRAKAN_SHOT_DIR");
        const std::string path = std::string(dir ? dir : ".") + "/ram_" + std::to_string(n++) + ".ram";
        if (std::FILE* rf = std::fopen(path.c_str(), "wb")) {
            std::fwrite(rdram, 1, PS2_RETAIL_RAM_SIZE, rf);
            std::fclose(rf);
            ilog("[in] ram dump %s\n", path.c_str());
        }
    }
    if (m.scripted()) {
        const ScriptEvents& ev = m.scriptEvents();
        if (ev.dualWield >= 0) {
            drakan_dual_wield::setEnabled(ev.dualWield != 0);
            ilog("[in] script dual_wield=%d\n", ev.dualWield);
        }
        for (const auto& [key, value] : ev.settings) {
            drakan_settings_host::harnessSetting(key, value);
            ilog("[in] script setting %s=%s\n", key.c_str(), value.c_str());
        }
        if (ev.menu != -2)
            g_menuForce = ev.menu;
        if (ev.logOn >= 0)
            g_logEvery = ev.logOn;
        for (const std::string& sh : ev.shots) {
            const char* dir = std::getenv("DRAKAN_SHOT_DIR");
            const std::string base = std::string(dir ? dir : ".") + "/";
            // The renderer's copy of the next presented image stays valid when the window is hidden or covered;
            // the desktop BMP is kept for older tools.
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
            gsr::requestWindowShot(base + sh + ".png");
#endif
            // The desktop BMP copies the screen where the window is: with DRAKAN_NO_ACTIVATE (window kept in the
            // background) that would be whatever else is on screen, so it is not taken.
            static const bool background = [] {
                const char* e = std::getenv("DRAKAN_NO_ACTIVATE");
                return e && *e == '1';
            }();
            const std::string path = base + "input_ingame_" + sh + ".bmp";
            ilog("[in] screenshot %s -> %s (t=%.3f frame=%d)\n", sh.c_str(),
                 background || screenshotWindowBmp(hostHwnd(), path.c_str()) ? "ok" : "FAILED", nowS(), m.frameNo());
        }
        for (const std::string& d : ev.dumps) {
            if (d.rfind("ram", 0) == 0) { // `dump ram_<label>`: whole guest RAM to <DRAKAN_SHOT_DIR>/<label>.ram
                                          // (diffing inventory / map state)
                const char* dir = std::getenv("DRAKAN_SHOT_DIR");
                const std::string path = std::string(dir ? dir : ".") + "/" + d + ".ram";
                if (std::FILE* rf = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(rdram, 1, PS2_RETAIL_RAM_SIZE, rf);
                    std::fclose(rf);
                    ilog("[in] ram dump %s\n", path.c_str());
                    ilog("[in-ram-time] label=%s seconds=%.6f frame=%d\n", d.c_str(), nowS(), m.frameNo());
                }
            } else
                dumpState(g, d.c_str());
        }
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
        for (const ScriptPlace& p : ev.places)
            drakan_playtest::requestPlace(p.pos, p.yaw, p.hasYaw);
#endif
        if (ev.quit) {
            ilog("[in] script quit at frame %d\n", m.frameNo());
            rt->requestStop();
        }
    }
    if (g_logEvery > 0 && (m.frameNo() % g_logEvery) == 0) {
        const uint32_t p = g_player.load();
        ilog("\n[in-log] t=%.2f frame=%d %s player=0x%x lookCalls=%d dx=%d dy=%d cap=%d foc=%d\n", nowS(), m.frameNo(),
             gameplay ? "play" : "menu", p, g_lookCalls.load(), m.frame().dx, m.frame().dy, m.captured() ? 1 : 0,
             m.frame().focused ? 1 : 0);
        if (p) {
            const uint32_t h = g.read32(p + 0x80);
            const uint32_t cx = g.read32(drakan_layout::kEngineContextPtr);
            const uint32_t ch = cx ? g.read32(cx + 0x4b4) : 0;
            const uint32_t ci = ch ? g.read32(ch + 0xfc) : 0;
            const uint32_t cam = ci ? g.read32(ci + 0x10) : 0;
            const uint32_t camObj = cam ? g.read32(cam + 0x148) : 0;
            auto camPos = [&](uint32_t i) { return camObj ? g.readF(camObj + 0x14 + 4 * i) : 0.f; };
            if (h)
                ilog("[in-pos] f=%d pos=(%.1f %.1f %.1f) row0=(%.4f %.4f %.4f) yawA=%.4f camPitch=%.4f camYaw=%.4f "
                     "st=%08x y_d4=%.1f spd=%.1f mv=%x/%x/%x jt=%d camPos=(%.1f %.1f %.1f) dt=%.5f\n",
                     m.frameNo(), g.readF(h + 0x14), g.readF(h + 0x18), g.readF(h + 0x1c), g.readF(h + 0x20),
                     g.readF(h + 0x24), g.readF(h + 0x28), std::atan2(g.readF(h + 0x28), g.readF(h + 0x20)),
                     cam ? g.readF(cam + 0x84) : 0.f, cam ? g.readF(cam + 0x90) : 0.f, g.read32(p + 0xc4),
                     g.readF(p + 0xd4), g.readF(p + 0x8), g.read32(p + 0x504), g.read32(p + 0x508), g.read32(p + 0x50c),
                     static_cast<int>(g.read32(p + 0xaf0)), camPos(0), camPos(1), camPos(2),
                     cx ? g.readF(cx + 0x24) : 0.f);
            // Rynn's animation records (0x303ff8: model = *(player+0x80)+0x50, record of layer n = *(model+0xe8) +
            // s16 *(model+0xdc)[n] * 0x80; +0 flags, +0x50 id, +0x54 speed, +0x58 time): layer player+0xaec (the
            // attack layer while ab0 bit 2 is set) and the base layer 0, with the action / request flags around them.
            const uint32_t mdl = h ? g.read32(h + 0x50) : 0;
            const uint32_t idxTab = mdl ? g.read32(mdl + 0xdc) : 0, recs = mdl ? g.read32(mdl + 0xe8) : 0;
            const auto layerRec = [&](uint32_t layer) {
                return idxTab && recs ? recs + uint32_t(int16_t(g.read16(idxTab + 2 * layer))) * 0x80u : 0u;
            };
            const uint32_t rec = layerRec(g.read32(p + 0xaec)), rec0 = layerRec(0);
            if (rec && rec0)
                ilog("[in-anim] f=%d anim=%x spd=%.3f t=%.3f rf=%x aec=%d base=%x/%.3f/%.3f/%x f90=%x f94=%x ab0=%x "
                     "ab4=%x b28=%x cc0=%x dt=%.4f\n",
                     m.frameNo(), g.read32(rec + 0x50), g.readF(rec + 0x54), g.readF(rec + 0x58), g.read32(rec),
                     int(g.read32(p + 0xaec)), g.read32(rec0 + 0x50), g.readF(rec0 + 0x54), g.readF(rec0 + 0x58),
                     g.read32(rec0), g.read32(p + 0x90), g.read32(p + 0x94), g.read32(p + 0xab0), g.read32(p + 0xab4),
                     g.read32(p + 0xb28), g.read32(p + 0xcc0), cx ? g.readF(cx + 0x24) : 0.f);
        }
        if (p && std::getenv("DRAKAN_INPUT_LOGDUMP"))
            dumpState(g, "log");
    }
    // Test aid (DRAKAN_DEBUG_OPEN_SHOP=<n>[,<n>...]): once Rynn has been under control for a while, open the level's
    // n-th shop (class 0x100ac objects in the entity table) through the game's own entry 33be50(any, shop); each
    // further number opens after the previous shop was closed and control returned. The screen factory behind it must
    // run on the real context, so it is tail-called like the title Quit box (docs/reference/save-slots.md).
    // Test aid (DRAKAN_DEBUG_SKILL_POINTS=<n>): unspent skill points for the Skills page, stored as the game keeps them
    // (rotr8(*0x4fbaf4 ^ *0x4fe86c)), once Rynn is under control.
    static int skillPoints =
        std::getenv("DRAKAN_DEBUG_SKILL_POINTS") ? std::atoi(std::getenv("DRAKAN_DEBUG_SKILL_POINTS")) : 0;
    if (skillPoints > 0 && gameplay && scr < 0 && g_playRun > 150) {
        const uint32_t n = uint32_t(skillPoints), rotated = (n << 8) | (n >> 24);
        g.write32(0x4fbaf4u, rotated ^ g.read32(drakan_layout::kHpKey));
        ilog("[in] debug skill points: %d\n", skillPoints);
        skillPoints = 0;
    }
    // Test aid (DRAKAN_DEBUG_GOLD=<n>): Rynn's gold, stored like the skill points (rotr8(*0x4fbae0 ^ *0x4fe86c)),
    // written once she is under control (before DRAKAN_DEBUG_OPEN_SHOP opens a shop on the same frame).
    static int debugGold = std::getenv("DRAKAN_DEBUG_GOLD") ? std::atoi(std::getenv("DRAKAN_DEBUG_GOLD")) : -1;
    if (debugGold >= 0 && gameplay && scr < 0 && g_playRun > 150) {
        const uint32_t n = uint32_t(debugGold), rotated = (n << 8) | (n >> 24);
        g.write32(0x4fbae0u, rotated ^ g.read32(drakan_layout::kHpKey));
        ilog("[in] debug gold: %d\n", debugGold);
        debugGold = -1;
    }
    debugOpenShop(g, c, gameplay && scr < 0 && g_playRun > 150);
    drakan_guest::runCurrentSequence(rdram, *c, *rt, breathCallbacks);
}

uint32_t cameraObject(RecompGuest& g) {
    const uint32_t ctx = g.read32(module().config().addrCtxPtr);
    const auto& layout = drakan_region::build().camera;
    const uint32_t handle = ctx ? g.read32(ctx + layout.contextCamera) : 0;
    const uint32_t inner = handle ? g.read32(handle + layout.handleInner) : 0;
    return inner ? g.read32(inner + layout.innerData) : 0;
}

const uint32_t kRotateLocal = drakan_region::guestAddress(0x13edd8u);
constexpr uint32_t kPalDragonController = 0x271e18u;
const uint32_t kDragonController = drakan_region::guestAddress(kPalDragonController);
const uint32_t kHoverLevel = kDragonController + (0x273778u - kPalDragonController);
const uint32_t kSteepDiveCorrection = kDragonController + (0x273998u - kPalDragonController);
PS2Runtime::RecompiledFunction g_origRotateLocal = nullptr;

void hookDragonPitchCorrection(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    // Controller A's hover levelling and steep-dive correction both undo mouse aim.
    const uint32_t caller = getRegU32(c, 31);
    if (c->pc == kRotateLocal && (caller == kHoverLevel || caller == kSteepDiveCorrection) &&
        module().holdsDragonPitch(getRegU32(c, 4))) {
        c->pc = caller;
        return;
    }
    g_origRotateLocal(rdram, c, rt);
}

void hookCameraUpdateLook(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    const uint32_t player = getRegU32(c, 4), limits = getRegU32(c, 5);
    const bool dragon = getRegU32(c, 6) != 0;
    RecompGuest g(rdram, c, rt);
    const uint32_t cam = cameraObject(g);
    if (!dragon && module().freeCombatAllowed(g, player, cam)) {
        // Explicit target lock and alternate aiming own their native camera.
        // freeCombatAllowed excludes both before clearing free-look orbit.
        g.writeF(cam + drakan_region::build().camera.cameraOrbit,
                 0); // direct mouse follows Rynn instead of orbiting around a target
    }
    beforeCameraUpdateLook(g, dragon, player);
    g_origCameraLook(rdram, c, rt); // sets pc = $ra when done; $ra itself is preserved
    g_player = player;
    g_limits = limits;
    g_lookFrame = module().frameNo();
    g_lookCalls++;
    afterCameraUpdateLook(g, player, limits, dragon);
}
bool cameraTraceEnabled() {
    static const bool enabled = [] {
        const char* trace = drakan_cfg::diagnosticValue("DRAKAN_CAMERA_TRACE");
        return trace && std::atoi(trace) != 0;
    }();
    return enabled;
}

// FUN_0041f848 (a0 = camera object): mode-6 camera tick, eases the camera position behind the player.
void hookCameraFollow(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    const uint32_t cam = getRegU32(c, 4);
    RecompGuest g(rdram, c, rt);
    // DRAKAN_CAMERA_TRACE=1: one [cam-tick] line per follow tick (camera position before the PC carry, after it and
    // after the native tick, the native follow fields), for camera jump investigations (issue 6 item 3).
    const bool trace = cameraTraceEnabled();
    const uint32_t obj = trace && cam ? g.read32(cam + drakan_region::build().camera.cameraTransform) : 0;
    float p0[3] = {}, p1[3] = {};
    if (obj)
        for (uint32_t i = 0; i < 3; ++i)
            p0[i] = g.readF(obj + 0x14 + 4 * i);
    beforeCameraFollow(g, cam);
    if (obj)
        for (uint32_t i = 0; i < 3; ++i)
            p1[i] = g.readF(obj + 0x14 + 4 * i);
    g_followCamera = cam; // the two hooks below read the target the tick's own world tests return
    g_followTarget = false;
    g_origCameraFollow(rdram, c, rt);
    g_followCamera = 0;
    if (g_followTarget)
        noteCameraTarget(g_followTargetAt); // the next tick's carry turns only the part up to it
    if (obj) {
        const uint32_t ctx = g.read32(module().config().addrCtxPtr);
        ilog(
            "[cam-tick] t=%.4f f=%d p0=(%.1f %.1f %.1f) p1=(%.1f %.1f %.1f) p2=(%.1f %.1f %.1f) tgt=%d(%.1f %.1f %.1f) "
            "fl=%x r210=%.3f r20c=%.3f b21c=%.3f dt=%.5f avg=%.5f\n",
            nowS(), module().frameNo(), p0[0], p0[1], p0[2], p1[0], p1[1], p1[2], g.readF(obj + 0x14),
            g.readF(obj + 0x18), g.readF(obj + 0x1c), g_followTarget ? 1 : 0, g_followTargetAt[0], g_followTargetAt[1],
            g_followTargetAt[2], g.read32(cam + 0x48), g.readF(cam + 0x210), g.readF(cam + 0x20c), g.readF(cam + 0x21c),
            ctx ? g.readF(ctx + 0x24) : 0.f, ctx ? g.readF(ctx + 0x3c) : 0.f);
    }
    afterCameraFollow(g, cam); // the over-the-shoulder view while the bow is aimed
}
// The follow tick tests its target against the world twice: FUN_0021ad48 (a0 camera, a1 target in / out, a2 origin,
// a3 = 1: rays to the near-plane corners), then FUN_0021b280 (same arguments, a3 = 0: the sweep against objects,
// which finds the walls of an interior). The target as the first call receives it, replaced by what the second call
// leaves in it, is the place the native camera eases to.
void hookCameraRays(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kCameraRays && g_followCamera && !g_followTarget && getRegU32(c, 4) == g_followCamera &&
        getRegU32(c, 7) != 0) {
        RecompGuest g(rdram, c, rt);
        const uint32_t target = getRegU32(c, 5);
        for (uint32_t i = 0; i < 3; ++i)
            g_followTargetAt[i] = g.readF(target + 4 * i);
        g_followTarget = true;
    }
    g_origCameraRays(rdram, c, rt);
}
void hookCameraObjects(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    const bool tick = c->pc == kCameraObjects && g_followCamera && g_followTarget &&
                      getRegU32(c, 4) == g_followCamera && getRegU32(c, 7) == 0;
    const uint32_t target = getRegU32(c, 5), origin = getRegU32(c, 6), ra = getRegU32(c, 31);
    // DRAKAN_CAMERA_TRACE=1 also logs the object sweep's own effect: origin, target in, target out and the result.
    const bool trace = cameraTraceEnabled();
    float in[3] = {}, from[3] = {};
    if (tick && trace) {
        RecompGuest g(rdram, c, rt);
        for (uint32_t i = 0; i < 3; ++i) {
            in[i] = g.readF(target + 4 * i);
            from[i] = g.readF(origin + 4 * i);
        }
    }
    g_origCameraObjects(rdram, c, rt);
    if (tick && c->pc == ra) { // not a call that was suspended and resumed: then the first call's target stands
        RecompGuest g(rdram, c, rt);
        for (uint32_t i = 0; i < 3; ++i)
            g_followTargetAt[i] = g.readF(target + 4 * i);
        if (trace)
            ilog("[cam-sweep] f=%d o=(%.1f %.1f %.1f) in=(%.1f %.1f %.1f) out=(%.1f %.1f %.1f) r=%u\n",
                 module().frameNo(), from[0], from[1], from[2], in[0], in[1], in[2], g_followTargetAt[0],
                 g_followTargetAt[1], g_followTargetAt[2], getRegU32(c, 2));
    }
}
const uint32_t kBowSightController = drakan_region::guestAddress(0x311220u);
const uint32_t kBowSightFinalize = drakan_region::guestAddress(0x32a608u);
const uint32_t kBowSightFinalizeReturn = drakan_region::guestAddress(0x218794u);
const uint32_t kBowSightGuard = drakan_region::guestAddress(0x458090u);
const uint32_t kBowSightClose = drakan_region::guestAddress(0x421418u);
const uint32_t kBowSightAxis = drakan_region::guestAddress(0x1e4c70u);
const uint32_t kBowAttackReset = drakan_region::guestAddress(0x307198u);
const uint32_t kPlayerBowMotion = drakan_region::guestAddress(0x32cf30u);
const uint32_t kArcherMotionReturn = drakan_region::guestAddress(0x301b7cu);

void hookBowSightController(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kBowSightController) {
        RecompGuest g(rdram, c, rt);
        module().captureBowSightJump(g, getRegU32(c, 4));
    }
    g_origBowSightController(rdram, c, rt);
}

// Camera dispatcher218350 selects32a608 for mode6+sight, separately from generic mode1 first-person.
void hookBowSightFinalize(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    g_origBowSightFinalize(rdram, c, rt);
    if (c->pc == kBowSightFinalizeReturn && getRegU32(c, 31) == kBowSightFinalizeReturn) {
        RecompGuest g(rdram, c, rt);
        module().stabilizeBowSightOrientation(g, cameraObject(g), c->pc);
    }
}

void hookBowSightGuard(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kBowSightGuard && getRegU32(c, 4) == getRegU32(c, 20)) {
        RecompGuest g(rdram, c, rt);
        if (module().restoreBowSightJump(g, getRegU32(c, 4), getRegU32(c, 31)) && bowLog())
            ilog("[bow] sight jump command preserved: player=%x\n", getRegU32(c, 4));
        module().updateBowSightLocomotion(g, getRegU32(c, 4), getRegU32(c, 31));
    }
    g_origBowSightGuard(rdram, c, rt);
}

void hookBowSightClose(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kBowSightClose) {
        RecompGuest g(rdram, c, rt);
        if (module().keepBowSightOnJump(g, getRegU32(c, 18), getRegU32(c, 4), getRegU32(c, 31))) {
            if (bowLog())
                ilog("[bow] sight retained on jump: player=%x\n", getRegU32(c, 18));
            c->pc = getRegU32(c, 31);
            return;
        }
    }
    g_origBowSightClose(rdram, c, rt);
}

void hookBowSightAxis(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kBowSightAxis) {
        RecompGuest g(rdram, c, rt);
        if (module().suppressBowSightForwardLook(g, getRegU32(c, 19), getRegU32(c, 31), getRegU32(c, 5))) {
            c->f[0] = 0.0f;
            c->pc = getRegU32(c, 31);
            return;
        }
    }
    g_origBowSightAxis(rdram, c, rt);
}

void installBowSightControls(PS2Runtime& rt) {
    // The committed keyboard-forward pitch correction is independent of the all-or-none sight controls below.
    g_origBowSightAxis = rt.lookupFunction(kBowSightAxis);
    if (g_origBowSightAxis)
        rt.replaceFunction(kBowSightAxis, &hookBowSightAxis);
    g_origBowSightFinalize = rt.lookupFunction(kBowSightFinalize);
    g_origBowSightController = rt.lookupFunction(kBowSightController);
    g_origBowSightGuard = rt.lookupFunction(kBowSightGuard);
    g_origBowSightClose = rt.lookupFunction(kBowSightClose);
    if (g_origBowSightFinalize && g_origBowSightController && g_origBowSightGuard && g_origBowSightClose) {
        g_bowSightControls = true;
        rt.replaceFunction(kBowSightFinalize, &hookBowSightFinalize);
        rt.replaceFunction(kBowSightController, &hookBowSightController);
        rt.replaceFunction(kBowSightGuard, &hookBowSightGuard);
        rt.replaceFunction(kBowSightClose, &hookBowSightClose);
    }
}

// FUN_0031da90's reset callback preserves the attack mask in s2 across this call. Change that register only at
// its known callback, preserving the actor's real airborne flags for the subsequent native animation setup.
void hookBowAttackReset(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == kBowAttackReset && getRegU32(c, 4) == getRegU32(c, 16)) {
        RecompGuest g(rdram, c, rt);
        const auto mask = getRegU32(c, 18);
        const auto adjusted = module().bowAttackMask(g, getRegU32(c, 4), getRegU32(c, 31), mask);
        if (adjusted != mask && bowLog())
            ilog("[bow] jumping attack gate: player=%x mask=%x->%x\n", getRegU32(c, 4), mask, adjusted);
        SET_GPR_U32(c, 18, adjusted);
    }
    g_origBowAttackReset(rdram, c, rt);
}

// FUN_0032cf30 (f12..f14 blend/start/rate, a0 = player, a1 = motion, a2 = channel): the player's motion setter.
// The bow channel override applies to attack start's first archer-clip call (return 0x301b7c).
void hookPlayerMotion(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    if constexpr (drakan_region::supports(drakan_region::Feature::OotfEncounters))
        if (c->pc == kPlayerBowMotion)
            drakan_crystals::selectUseMotion(rdram, *c);
#endif
    if (c->pc == kPlayerBowMotion && bowLog2())
        ilog("[bow] motion call: ret=%x player=%x source=%x channel=%u\n", getRegU32(c, 31), getRegU32(c, 4),
             getRegU32(c, 5), getRegU32(c, 6));
    if (c->pc == kPlayerBowMotion && getRegU32(c, 31) == kArcherMotionReturn && getRegU32(c, 6) == 0) {
        RecompGuest g(rdram, c, rt);
        if (bowLog())
            ilog("[bow] archer clip call: player=%x source=%x blend=%g\n", getRegU32(c, 4), getRegU32(c, 5), 0.0);
        const uint32_t channel = module().bowShotChannel(g, getRegU32(c, 4), getRegU32(c, 31), 0);
        SET_GPR_U32(c, 6, channel);
    }
    g_origPlayerMotion(rdram, c, rt);
}

// FUN_0020e6c8 (a0 = bow object): launches the nocked arrow along its matrix, retargeted for a native target.
void hookBowLaunch(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc != drakan_region::guestAddress(kBowLaunch)) {
        g_origBowLaunch(rdram, c, rt);
        return;
    }
    const uint32_t bow = getRegU32(c, 4);
    RecompGuest g(rdram, c, rt);
    beforeBowLaunch(g, bow);
    if (g_bowSightControls)
        module().beforeBowSightLaunch(g, bow);
    // Reserve ray arguments above the nested selector's stack. RecompGuest::call copies this SP and native callees
    // grow down from it, so their frames cannot overwrite our arguments. Restore before entering the real launch.
    const uint32_t sp = getRegU32(c, 29);
    if (bowLog())
        ilog("[bow] launch entry: bow=%x sp=%x\n", bow, sp);
    uint16_t target = 0;
    if (sp >= 0x100080u && sp < PS2_RAM_SIZE) {
        SET_GPR_U32(c, 29, sp - 64);
        target = module().bowAutoTarget(g, bow, sp - 48);
        SET_GPR_U32(c, 29, sp);
    }
    const uint32_t context = g.read32(module().config().addrCtxPtr);
    const uint32_t actor = context ? g.read32(context + drakan_layout::engine::kControlledActor) : 0;
    const uint32_t inner = actor ? g.read32(actor + 0xfc) : 0;
    const uint32_t player = inner ? g.read32(inner + 0x10) : 0;
    if (target && player) {
        // Only the arrow launch borrows a target: no persistent lock or camera change. The native launch retains
        // its own ballistic solution, arrow properties, damage, ammunition and animation cooldown.
        const uint16_t old = g.read16(player + 0x4da);
        g.write8(player + 0x4da, static_cast<uint8_t>(target));
        g.write8(player + 0x4db, static_cast<uint8_t>(target >> 8));
        withTemporaryGuestState([&] { g_origBowLaunch(rdram, c, rt); },
                                [&] {
                                    g.write8(player + 0x4da, static_cast<uint8_t>(old));
                                    g.write8(player + 0x4db, static_cast<uint8_t>(old >> 8));
                                });
        ilog("[bow] third-person autoaim target=%u player=%x\n", target, player);
        return;
    }
    g_origBowLaunch(rdram, c, rt);
}

void installBowAimHooks(PS2Runtime& rt) {
    g_origBowAttackReset = rt.lookupFunction(kBowAttackReset);
    if (g_origBowAttackReset)
        rt.replaceFunction(kBowAttackReset, &hookBowAttackReset);
    g_origPlayerMotion = rt.lookupFunction(kPlayerBowMotion);
    if (g_origPlayerMotion)
        rt.replaceFunction(kPlayerBowMotion, &hookPlayerMotion);
    installBowSightControls(rt);
    const auto launch = drakan_region::guestAddress(kBowLaunch);
    g_origBowLaunch = rt.lookupFunction(launch);
    if (g_origBowLaunch)
        rt.replaceFunction(launch, &hookBowLaunch);
}

// FUN_002113b8 (a0 = player): the player's "no arrows" handler (message 0x104c). After the quiver's last arrow it left
// the bow shot running for good and Rynn locked up (bowAttackLeftWithoutArrows, docs/journal/2026-11-28/
// bow-spam-lockup.md); end that shot with the bow's own end of shot 0x305460, as the bow update 0x20ff00 does when the
// archer clip finishes, then let the handler put the Stand on as before. Checked on entry: the handler's own motion
// call can yield, and a resumed handler (pc inside it) is left alone.
void hookNoArrows(uint8_t* rdram, R5900Context* c, PS2Runtime* rt) {
    if (c->pc == drakan_region::guestAddress(0x2113b8u)) {
        const uint32_t player = getRegU32(c, 4);
        RecompGuest g(rdram, c, rt);
        const auto& profile = drakan_region::build();
        if (bowAttackLeftWithoutArrows(g, player, profile.camera, profile.frame.playerMotionFlags)) {
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 16)
                ilog("[bow] no arrows left: the running shot is ended (player=%x)\n", player);
            g.call(GuestCall(drakan_region::guestAddress(0x305460u)).arg(player));
        }
    }
    g_origNoArrows(rdram, c, rt);
}

} // namespace

void drakanInstallParryAudit(PS2Runtime& rt) {
    if constexpr (drakan_region::supports(drakan_region::Feature::ParryAudit))
        installParryAudit(rt);
}

void drakanInstallBowEmptyQuiver(PS2Runtime& rt) {
    if constexpr (!drakan_region::supports(drakan_region::Feature::BowEmptyQuiver))
        return;
    const char* env = std::getenv("DRAKAN_BOW_EMPTY_QUIVER");
    if (env && *env == '0')
        return;
    const uint32_t noArrows = drakan_region::guestAddress(0x2113b8u);
    g_origNoArrows = rt.lookupFunction(noArrows);
    if (g_origNoArrows && rt.hasFunction(drakan_region::guestAddress(0x305460u)))
        rt.replaceFunction(noArrows, &hookNoArrows);
}

namespace drakan_tab {
namespace {
std::atomic<int> g_enabled{-1};
}
bool enabled() {
    int v = g_enabled.load();
    if (v < 0) {
        const std::string mode =
            drakan_cfg::getString("general", "inventory_screen", "DRAKAN_INVENTORY_SCREEN", "native");
        v = (mode == "modern" || mode == "MODERN" || mode == "Modern") ? 1 : 0;
        g_enabled.store(v);
    }
    return v == 1;
}
void setEnabled(bool on) {
    g_enabled.store(on ? 1 : 0);
}
Shared& shared() {
    static Shared s;
    return s;
}
namespace {
bool modernSetting(const char* key, const char* env) {
    const std::string mode = drakan_cfg::getString("general", key, env, "modern");
    return !(mode == "native" || mode == "NATIVE" || mode == "Native" || mode == "0");
}
} // namespace
bool stripModern() {
    static const bool v = modernSetting("strip_screen", "DRAKAN_STRIP_SCREEN");
    return v;
}
bool mapModern() {
    static const bool v = modernSetting("map_screen", "DRAKAN_MAP_SCREEN");
    return v;
}
std::string levelDisplayName(const std::string& level) {
    const size_t dash = level.find(" - ");
    return dash == std::string::npos ? level : level.substr(dash + 3);
}
} // namespace drakan_tab

namespace drakan_pause_screen {
namespace {
std::atomic<int> g_enabled{-1};
}
bool enabled() {
    int v = g_enabled.load();
    if (v < 0) {
        const std::string mode = drakan_cfg::getString("general", "pause_menu", "DRAKAN_PAUSE_MENU", "native");
        v = (mode == "modern" || mode == "MODERN" || mode == "Modern") ? 1 : 0;
        g_enabled.store(v);
    }
    return v == 1;
}
void setEnabled(bool on) {
    g_enabled.store(on ? 1 : 0);
}
Shared& shared() {
    static Shared s;
    return s;
}
} // namespace drakan_pause_screen

namespace drakan_menu_screens {
namespace {
std::atomic<int> g_save{-1}, g_title{-1};
std::atomic<bool> g_titleChosen{false}; // the player picked the title style in the settings during this run
bool modernMode(std::atomic<int>& v, const char* key, const char* env) {
    int on = v.load();
    if (on < 0) {
        const std::string mode = drakan_cfg::getString("general", key, env, "native");
        on = (mode == "modern" || mode == "MODERN" || mode == "Modern") ? 1 : 0;
        v.store(on);
    }
    return on == 1;
}
} // namespace
bool saveModern() {
    return modernMode(g_save, "save_menu", "DRAKAN_SAVE_MENU");
}
void setSaveModern(bool on) {
    g_save.store(on ? 1 : 0);
}
bool titleModern() {
    // An explicit title_menu (drakan.ini or DRAKAN_TITLE_MENU, i.e. the player's Gameplay > Title menu pick saved in an
    // earlier run) wins. Original keeps the game's own title and offers extra pages through the shortcut bar.
    // A missing value still defaults to Modern when there are campaigns or new packs to present.
    if (g_titleChosen.load())
        return g_title.load() == 1;
    const std::string explicitMode = drakan_cfg::getString("general", "title_menu", "DRAKAN_TITLE_MENU", "");
    if (!explicitMode.empty())
        return modernMode(g_title, "title_menu", "DRAKAN_TITLE_MENU");
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    if (drakan_settings_host::modsNoticeWanted())
        return true;
#endif
    return drakan_game::offerChoice() || modernMode(g_title, "title_menu", "DRAKAN_TITLE_MENU");
}
void setTitleModern(bool on) {
    g_title.store(on ? 1 : 0);
}
void chooseTitleModern(bool on) {
    g_title.store(on ? 1 : 0);
    g_titleChosen.store(true);
}
Shared& shared() {
    static Shared s;
    return s;
}
double clockSeconds() {
    return nowS();
}
} // namespace drakan_menu_screens

bool drakanInterceptQuickInventoryCommand(drakan_input::IGuest& guest, const drakan_input::GuestCall& call) {
    const auto& input = module();
    return drakan_region::supports(drakan_region::Feature::DirectCommands) &&
           g_quickInventory.intercept(guest, call, drakan_region::guestAddress(0x131fa8u),
                                      !input.menuActive() && input.frame().focused && !input.suspended(), ilog);
}

uint16_t drakanQuickInventoryCommandButtons(drakan_input::IGuest& guest, bool gameplay) {
    const auto& input = module();
    return g_quickInventory.buttons(guest,
                                    gameplay && !input.menuActive() && input.frame().focused && !input.suspended());
}

void drakanApplyQuickInventoryPad(uint8_t pad[32], uint16_t commandButtons) {
    applyQuickInventoryPad(pad, commandButtons);
}

void drakanInstallQuickSlots(PS2Runtime& rt) {
    installQuickInventoryHooks(rt);
}

void drakanTickQuickSlots(uint8_t* ram, R5900Context* context, PS2Runtime* runtime, int screen, bool gameplay) {
    RecompGuest guest(ram, context, runtime);
    quickSlotsTick(guest, screen, gameplay);
}

void drakanQuickSlotPadSample(uint8_t* ram, R5900Context* context, PS2Runtime* runtime, uint8_t pad[32]) {
    RecompGuest guest(ram, context, runtime);
    applyQuickInventoryPad(pad, drakanQuickInventoryCommandButtons(guest));
}

#if defined(PS2X_HAVE_DRAKAN_INPUT)
void drakanInitHostInput(const std::string& ini) {
#if defined(_WIN32)
    // The module receives raw input in its own window. The host window is for cursor clipping and hiding.
    init(nullptr, ini.c_str());
    module().setCaptureWindow(hostHwnd());
#elif defined(__EMSCRIPTEN__)
    drakan_input_web::install();
    init(drakan_win::handle(), ini.c_str());
#else
    drakan_input_glfw::install();
    init(drakan_win::handle(), ini.c_str());
#endif
}

static void installHostedInventory(PS2Runtime& rt) {
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryViews)) {
        installInventoryViewHooks(rt);
        const uint32_t dialog = drakan_region::guestAddress(0x2c94a8u);
        g_origTabDialogFrame = rt.lookupFunction(dialog);
        if (g_origTabDialogFrame)
            rt.replaceFunction(dialog, &hookTabDialogFrame);
    }
}

void drakanInstallRegionMenus(PS2Runtime& rt) {
    g_t0 = std::chrono::steady_clock::now();
    installHostedInventory(rt);
    installPauseScreenHooks(rt);
    installMenuScreenHooks(rt);
    installMapMouseHooks(rt);
}

void drakanInstallNativeInventoryMouse(PS2Runtime& rt) {
    installNativeInventoryInteractionHooks(rt);
}

void drakanMenuSoundBoundary(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    menuSoundBoundary(ram, c, rt);
}

void drakanTickRegionMenus(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    RecompGuest guest(ram, c, rt);
    if (drakan_region::supports(drakan_region::Feature::ModernPause) && g_origPauseHandler)
        pauseTick(ram, guest);
    else
        hiddenDrawRestorePending(guest);
    menuScreensTick(ram, c, rt, guest);
}

bool drakanKeepTitleAfterModernQuit(int screen) {
    return screen == static_cast<int>(drakan_region::build().inputFlow.titleScreen) &&
           g_pauseQuitToTitle.exchange(false) &&
           std::chrono::steady_clock::now() - g_pauseQuitToTitleAt < std::chrono::seconds(30);
}

// Both input integrations install the same audited camera hooks.
void drakanInstallDirectMouse(PS2Runtime& rt) {
    using namespace drakan_region;
    if (!supports(Feature::DirectMouseLook))
        return;
    module().setCameraProfile(inputCameraProfile());
    g_origCameraLook = rt.lookupFunction(guestAddress(kCameraUpdateLook));
    g_origCameraFollow = rt.lookupFunction(guestAddress(kCameraFollowTick));
    if (!g_origCameraLook || !g_origCameraFollow)
        throw std::runtime_error("Disc profile camera hook is missing");
    const int skip = std::getenv("DRAKAN_INPUT_SKIP") ? std::atoi(std::getenv("DRAKAN_INPUT_SKIP")) : 0;
    if (!(skip & 2))
        rt.replaceFunction(guestAddress(kCameraUpdateLook), &hookCameraUpdateLook);
    if (!(skip & 32))
        rt.replaceFunction(guestAddress(kCameraFollowTick), &hookCameraFollow);
    if constexpr (supports(Feature::BowAim))
        if (!(skip & 64))
            installBowAimHooks(rt);
    if constexpr (supports(Feature::DragonPitchHold)) {
        g_origRotateLocal = rt.lookupFunction(kRotateLocal);
        if (g_origRotateLocal)
            rt.replaceFunction(kRotateLocal, &hookDragonPitchCorrection);
    }
    if (!(skip & 32) && build().identityAddresses && rt.hasFunction(kCameraRays) && rt.hasFunction(kCameraObjects)) {
        g_origCameraRays = rt.lookupFunction(kCameraRays);
        g_origCameraObjects = rt.lookupFunction(kCameraObjects);
        rt.replaceFunction(kCameraRays, &hookCameraRays);
        rt.replaceFunction(kCameraObjects, &hookCameraObjects);
    }
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    if constexpr (supports(Feature::DragonTargetLock))
        dragon_lock::install(rt);
#endif
    ilog("[input] %s: profile-driven direct mouse look active\n", build().id);
}

bool drakanInputGameplay(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    return inputGameplay(guest, ram, module().frameNo() + 1);
}

bool drakanInputAutostartReady(int playRun) {
    return drakan_input_flow::autostartReady(g_lookCalls.load(), playRun);
}

void drakanInputBeforePadMgr(uint8_t* ram, R5900Context* context, PS2Runtime* runtime, bool gameplay) {
    RecompGuest guest(ram, context, runtime);
    drakan_parry_audit::frame = module().frameNo();
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    drakan_dragon_breath::recoverMountedRider(ram, gameplay);
    if constexpr (drakan_region::supports(drakan_region::Feature::GhostActors))
        drakan_ghost::beforePadMgr(guest, module());
    if constexpr (drakan_region::supports(drakan_region::Feature::PeerSessions))
        drakan_netplay::beforePadMgr(ram);
    if constexpr (drakan_region::supports(drakan_region::Feature::CampaignCoop))
        drakan_coop::beforePadMgr(guest, ram);
    if constexpr (drakan_region::supports(drakan_region::Feature::Arena)) {
        drakan_pvp::beforePadMgr(guest, ram);
        drakan_arena::beforePadMgr(guest, ram);
        if (drakan_arena::takeUseTap())
            module().injectPadTap(Pad::L1, 2);
    }
    if constexpr (drakan_region::supports(drakan_region::Feature::GhostActors))
        drakan_playtest::beforePadMgr(guest, ram);
#endif
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryViews))
        inventoryViewsTick(guest, activeScreenId(ram), gameplay);
    const bool dragon = module().controlledDragon(guest);
    if constexpr (drakan_region::supports(drakan_region::Feature::DragonTargetLock))
        dragon_lock::tick(guest, ram, dragon, gameplay);
    module().beforePadMgrUpdate(guest, dragon, drakan_game::current() == drakan_game::Game::Ootf);
    if constexpr (drakan_region::supports(drakan_region::Feature::BowAim))
        module().updateBowAim(guest);
}

void drakanConfigureLiveInput() {
    const char* live = std::getenv("DRAKAN_INPUT_LIVE");
    if (!live || !*live || !module().scripted())
        return;
    module().setLiveInput(live);
    g_live = true;
    const std::string statusPath = std::string(live) + ".status";
    if (std::FILE* status = std::fopen(statusPath.c_str(), "w")) {
        std::fprintf(status, "status 0x%llx\n",
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_liveStatus)));
        std::fclose(status);
    }
    ilog("[input] live input from '%s' (status block in %s)\n", live, statusPath.c_str());
}

void drakanPublishLiveInput(uint8_t* rdram, int screen, bool gameplay, int playRun) {
    if (!g_live)
        return;
    g_liveStatus.rdram = reinterpret_cast<uintptr_t>(rdram);
    g_liveStatus.ramSize = PS2_RAM_SIZE;
    g_liveStatus.frame = module().frameNo();
    g_liveStatus.playRun = playRun;
    g_liveStatus.screen = screen;
    g_liveStatus.gameplay = gameplay ? 1 : 0;
    g_liveStatus.liveApplied = module().liveApplied();
    ++g_liveStatus.seq;
}

void drakanTickQuickSave(uint8_t* ram, R5900Context* context, PS2Runtime* runtime, int screen, bool gameplay) {
    RecompGuest guest(ram, context, runtime);
    quickSaveTick(ram, context, runtime, guest, screen, gameplay);
}

// The debug menu around the basic-input PadMgr hook (drakan_overrides.cpp, discs without AdvancedInput).
void drakanDebugMenuBeforePadMgr(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    drakan_debug_menu::beforePadMgr(guest, module(), drakan_settings_host::isOpen());
}
void drakanDebugMenuAfterPadMgr(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    drakan_debug_menu::afterPadMgr(guest);
}

void drakanInputAfterMovement(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    module().afterMovementInput(guest);
}

void drakanInputAfterMenu(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    module().afterMenuInput(guest);
}

void drakanInputAfterCommands(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    drakan_guest::runCurrentSequence(ram, *context, *runtime, module().afterCommandInput(guest));
}

void drakanInputDebugOpenShop(uint8_t* ram, R5900Context* context, PS2Runtime* runtime, bool ready) {
    RecompGuest guest(ram, context, runtime);
    debugOpenShop(guest, context, ready);
}

void drakanInstallInput(PS2Runtime& rt) {
    module().setDirectLookAvailable(drakan_region::supports(drakan_region::Feature::DirectMouseLook));
    const char* dragonTrace = drakan_cfg::diagnosticValue("DRAKAN_DRAGON_TRACE");
    module().enableDragonTrace(dragonTrace && dragonTrace[0] && dragonTrace[0] != '0');
    const char* on = std::getenv("DRAKAN_INPUT");
    if (on && on[0] == '0') {
        ilog("[input] DRAKAN_INPUT=0: stock scePad stubs kept\n");
        return;
    }
    g_t0 = std::chrono::steady_clock::now();
    if (const char* lf = std::getenv("DRAKAN_INPUT_LOGFILE"))
        g_lf = std::fopen(lf, "w");
    if (const char* e = std::getenv("DRAKAN_AUTOPRESS"))
        g_autoPressMs = std::atol(e);
    if (const char* e = std::getenv("DRAKAN_AUTOPRESS_UNTIL"))
        g_autoPressUntil = std::atol(e);
    g_autoPressStopAfterLoad = std::getenv("DRAKAN_AUTOPRESS_STOP_AFTER_LOAD") != nullptr;
    if (const char* e = std::getenv("DRAKAN_INPUT_AUTOSTART"))
        g_autoStart = std::atoi(e) != 0;
    g_debugKeys = std::getenv("DRAKAN_INPUT_DEBUGKEYS") && std::atoi(std::getenv("DRAKAN_INPUT_DEBUGKEYS")) != 0;
    if (const char* e = std::getenv("DRAKAN_INPUT_SCREEN_LAYER"))
        g_noScreenLayer = std::atoi(e) == 0;
    if (const char* e = std::getenv("DRAKAN_INPUT_MENU"))
        g_menuForce = std::atoi(e) ? 1 : 0;
    if (const char* e = drakan_cfg::diagnosticValue("DRAKAN_INPUT_LOG", "60")) {
        g_logEvery = std::atoi(e);
        g_hookLog = 400;
    }
    std::string ini;
    if (const char* e = std::getenv("DRAKAN_INPUT_INI"))
        ini = e;
    else
        ini = drakan_cfg::exeDir() + "drakan_input.ini";

    const char* script = std::getenv("DRAKAN_INPUT_SCRIPT");
    if (script && script[0]) {
        std::string warn;
        Config cfg = Config::loadOrCreate(ini, &warn);
        if (!warn.empty())
            ilog("[input] %s: %s", ini.c_str(), warn.c_str());
        module().initHeadless(cfg);
        std::string err;
        if (!module().loadScript(script, &err))
            ilog("[input] script '%s' not loaded: %s\n", script, err.c_str());
        else
            ilog("[input] SCRIPTED host input from '%s'%s%s\n", script, err.empty() ? "" : "\n", err.c_str());
        // A recipe line the parser rejected (no time prefix, unknown command) used to be skipped silently and the run
        // went on with a different script than written. Stop at once unless DRAKAN_INPUT_SCRIPT_LENIENT is set.
        if (!err.empty() && !std::getenv("DRAKAN_INPUT_SCRIPT_LENIENT")) {
            ilog("[input] FATAL: script '%s' has rejected lines (set DRAKAN_INPUT_SCRIPT_LENIENT=1 to skip them)\n",
                 script);
            std::fflush(nullptr);
            rt.requestStop(); // the normal stop path: logs flush, audio and the GS shut down in order
            return;
        }
        drakanConfigureLiveInput();
    } else {
        drakanInitHostInput(ini);
    }
    if (const char* wp = std::getenv("DRAKAN_WINDOW_POS")) // test aid: put the window somewhere nobody else covers it
    {
        int x = 0, y = 0;
        if (std::sscanf(wp, "%d,%d", &x, &y) == 2) {
            if (drakan_win::handle())
                drakan_win::setPosition(x, y);
            else
                SetWindowPosition(x, y);
        }
        makeWindowTopmost(hostHwnd());
    }
    if (!drakan_win::handle())
        SetExitKey(0); // raylib's default exit key is Esc: Esc is the game's pause key (and the module's mouse release)

    installHostedInventory(rt);       // the mouse and content hooks below wrap these
    installCampaignSpellHooks(rt);    // a campaign without spells: no casting, no mana orb
    installCampaignTreasureHooks(rt); // a campaign without treasure: no gold or trinket drops
    installPauseScreenHooks(rt);
    installMenuScreenHooks(rt);
    installMapMouseHooks(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryGridMouse))
        installNativeInventoryInteractionHooks(rt);
    g_origPadMgrUpdate = rt.lookupFunction(kPadMgrUpdate);
    const int skip = g_skipBits = std::getenv("DRAKAN_INPUT_SKIP") ? std::atoi(std::getenv("DRAKAN_INPUT_SKIP"))
                                                                   : 0; // debug: 1 = PadMgr hook, 2 = camera hook
    if (!(skip & 1))
        rt.replaceFunction(kPadMgrUpdate, &hookPadMgrUpdate);
    drakanInstallDirectMouse(rt);
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    drakan_world::configure();
    drakan_ghost::install(rt);
    drakan_netplay::install(rt);
    drakan_coop::install(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::Arena)) {
        drakan_pvp::install(rt);
        drakan_arena::install(rt);
    }
    drakan_crystals::install(rt);
    drakan_dragon_breath::install(rt);
#endif
    if constexpr (drakan_region::supports(drakan_region::Feature::DebugMenu))
        drakan_debug_menu::install(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::QuickSlots))
        drakanInstallQuickSlots(rt);
    if constexpr (drakan_region::build().identityAddresses &&
                  drakan_region::supports(drakan_region::Feature::AdvancedInput))
        installBowHudHooks(rt);
    rt.replaceFunction(kPadInit, &hookPadInit);
    rt.replaceFunction(kPadPortOpen, &hookPadPortOpen);
    rt.replaceFunction(kPadGetState, &hookPadGetState);
    rt.replaceFunction(kPadSetMainMode, &hookPadSetMainMode);
    rt.replaceFunction(kPadSetActDirect, &hookPadSetActDirect);
    rt.replaceFunction(kPadRead, &hookPadRead);
    ilog("[input] mouse+keyboard input active (config %s)\n", ini.c_str());
}

#else
// Retain the portable direct-camera owner and input accumulator. Only the
// platform-free modern menu hooks and their native transaction executors are
// shared here; neither host installs a second PadMgr/camera hook.
void drakanInstallPortableMenuHooks(PS2Runtime& rt) {
    g_t0 = std::chrono::steady_clock::now();
    installPauseScreenHooks(rt);
    installMenuScreenHooks(rt);
    installMapMouseHooks(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::InventoryGridMouse))
        installNativeInventoryInteractionHooks(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::QuickSlots))
        drakanInstallQuickSlots(rt);
    if constexpr (drakan_region::supports(drakan_region::Feature::BowAim))
        installBowAimHooks(rt);
    if constexpr (drakan_region::build().identityAddresses &&
                  drakan_region::supports(drakan_region::Feature::AdvancedInput))
        installBowHudHooks(rt);
}
void drakanPortableDebugShop(drakan_input::IGuest& guest, R5900Context* context, bool gameplay) {
    static unsigned controlledFrames = 0;
    controlledFrames = gameplay ? std::min(151u, controlledFrames + 1) : 0u;
    debugOpenShop(guest, context, controlledFrames > 150);
}

void drakanPortableMenuBoundary(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    menuSoundBoundary(ram, context, runtime);
}
void drakanTickPortableMenuHooks(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    RecompGuest guest(ram, context, runtime);
    drakan_parry_audit::frame = module().frameNo();
    drakan_menus::tick(ram, context, runtime);
    const int screen = activeScreenId(ram);
    const drakan_input_flow::Reader flow({ram, PS2_RAM_SIZE});
    drakan_pause::tickInput(module(), screen, flow.gameplay(), flow.scripted());
    pauseTick(ram, guest);
    menuScreensTick(ram, context, runtime, guest);
    const bool gameplay = screen < 0 && !flow.scripted();
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
    drakan_dragon_breath::recoverMountedRider(ram, gameplay && flow.gameplay());
#endif
    quickSaveTick(ram, context, runtime, guest, screen, gameplay);
}
#endif
#endif // input / portable modern menu glue
