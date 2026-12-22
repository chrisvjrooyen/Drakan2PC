// Drakan mouse + keyboard input module: integration API. See README.md for the exact wiring.
#pragma once
#include "input/Config.h"
#include "input/CameraProfile.h"
#include "input/DragonSteer.h"
#include "input/FrameInput.h"
#include "input/GuestInterface.h"
#include "input/HostInput.h"
#include "input/MenuMouse.h"
#include "input/PadSynth.h"
#include "input/Script.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <utility>

namespace drakan_input {

enum class DebugFlightInput { None, Camera, Rynn };

class InputModule {
public:
    InputModule();
    ~InputModule();

    // hwnd: game window (or nullptr for a private raw-input thread). Config file is created with defaults if absent.
    // Returns false only if the host side could not start (the module still works with injected frames).
    bool init(void* hwnd, const std::string& configPath);
    // Headless (tests): no Win32; frames are supplied through beginFrame(const FrameInput&).
    void initHeadless(const Config& cfg);
    void enableDragonTrace(bool enabled) { dragonTrace_ = enabled; }
    void shutdown();

    bool onWindowMessage(void* hwnd, unsigned msg, uintptr_t wParam, intptr_t lParam, intptr_t* result);

    // Once per game frame, before the pad is read (e.g. at the first scePadRead after PadMgr_Update starts).
    void beginFrame();
    void beginFrame(const FrameInput& injected);         // tests / live window
    void beginExternalFrame(const FrameInput& injected); // supplied snapshot plus one guest-frame counter tick
    // Portable hosts own pointer lock/capture on their window thread. A value
    // supplied here overrides only capture policy, leaving keyboard/pad input
    // active. Native Windows keeps the module's default capture state machine.
    void setExternalCapture(bool captured) { externalCapture_.store(captured ? 1 : 0); }

    // scePadRead replacement. Writes the 32-byte sample for port 0 and returns true; returns false for other ports
    // (the hook should then return 0 = "no data").
    bool fillPadSample(int port, int slot, uint8_t out[32]);

    // After-hook for Camera_UpdateLook (0x44e4a8) (a0 = player, a1 = float* limits, a2 = dragon mode).
    // Returns true when mouse look was applied.
    bool afterCameraUpdateLook(IGuest& g, uint32_t playerAddr, uint32_t limitsAddr, bool dragonMode);
    // Before-hook for Camera_UpdateLook: while the mouse looks (direct mode, captured, no pad right stick) the game's
    // "stick position mode" flag is cleared for the duration of the call so the game does not re-centre the pitch;
    // afterCameraUpdateLook restores it. Supply the actual callback player to enable narrowly scoped aim-pitch
    // persistence. The legacy two-argument call only suppresses position mode; it cannot snapshot a player.
    void beforeCameraUpdateLook(IGuest& g, bool dragonMode, uint32_t playerAddr = 0);
    // Around the on-foot camera tick FUN_0041f848 (cam = its argument): the camera position eases towards its place
    // behind Rynn by min(1, cam+0x210 * average dt) per tick, with cam+0x210 near the camera's "Rubber Band Strength"
    // (2/s, a ~0.5 s lag), so turns swing round late. While mouse / keyboard steer, beforeCameraFollow turns the
    // camera's previous position round Rynn's anchor by her turn and the pitch change since the last tick, and sets
    // cam+0x210 to `[mouse] camera_follow` (the native value goes back after ownership has been gone for a while).
    // Turns and looking up / down stay locked to her; her travel keeps the native easing and collision handling.
    void beforeCameraFollow(IGuest& g, uint32_t cam);
    // The camera target the native tick's own world tests returned this tick (the glue reads it from inside
    // FUN_0041f848). The carry of the next tick turns only the part up to it (input/CameraCarry.h).
    void noteCameraTarget(const float target[3]);
    // After FUN_0041f848: while the bow is aimed with the held button, the camera is moved over Rynn's right shoulder
    // (src/BowAim.cpp). The shift only changes the presented view: beforeCameraFollow takes it back out before the
    // next native tick, so the native easing and collision always work on the unshifted position.
    void afterCameraFollow(IGuest& g, uint32_t cam);
    void undoBowCameraShift(IGuest& g, uint32_t cam);
    // ---- modern bow aiming (`[mouse] bow_aim = modern`, src/BowAim.cpp, docs/reference/input.md section 16)
    // EE thread, before every PadMgr_Update: is Rynn's bow out (player+0xe90 == 5, native sight closed, on foot in
    // gameplay, mouse / keyboard owner)? Also runs the aim zoom on the camera's target FOV (cam+0x60).
    void updateBowAim(IGuest& g);
    // Before the native arrow launch FUN_0020e6c8 (bow = its argument): points the arrow of a shot started by
    // releasing the aim button at the crosshair (the camera's centre ray), unless a target is locked.
    void beforeBowLaunch(IGuest& g, uint32_t bow);
    bool beforeBowSightLaunch(IGuest& g, uint32_t bow);
    // OotF third-person autoaim: native visible-target selection around the camera centre. scratch is a caller-owned
    // 32-byte guest stack block above the guest call's stack pointer. Returns a temporary target handle or zero.
    uint16_t bowAutoTarget(IGuest& g, uint32_t bow, uint32_t scratch);
    // Enabled mod sidecars, in load order. Replaces only imported-bow automatic aiming metadata.
    size_t setBowAimFiles(const std::vector<std::pair<std::string, std::string>>& files);
    // At the native attack gate's reset callback, permit the original PC bow's jumping state without changing
    // the actor state or any other native refusal condition. Unrecognized callers/masks remain native.
    uint32_t bowAttackMask(IGuest& g, uint32_t player, uint32_t caller, uint32_t mask);
    // At the native motion setter 0x32cf30 called from attack start (return 0x301b7c): the channel for the archer
    // clip. A local airborne bow shot moves from the base channel (0) to the torso channel, so the jump keeps going.
    uint32_t bowShotChannel(IGuest& g, uint32_t player, uint32_t caller, uint32_t channel);
    void captureBowSightJump(IGuest& g, uint32_t player);
    bool restoreBowSightJump(IGuest& g, uint32_t player, uint32_t caller);
    bool keepBowSightOnJump(IGuest& g, uint32_t player, uint32_t cam, uint32_t caller);
    bool suppressBowSightForwardLook(IGuest& g, uint32_t player, uint32_t caller, uint32_t axis);
    bool updateBowSightLocomotion(IGuest& g, uint32_t player, uint32_t caller);
    bool stabilizeBowSightOrientation(IGuest& g, uint32_t camera, uint32_t caller);
    // While aiming (modern) or with the native bow sight open: draw a crosshair at the centre of the game image
    // (overlay thread).
    bool bowCrosshairVisible() const {
        return (bowAiming_.load() || bowSightOpen_.load()) && !hostOwned() && !menuActive_.load();
    }
    // Before-hook for PadMgr_Update: A / D strafe (on foot, and on Arokh in any mode with [keyboard] dragon_strafe) by
    // pointing the left stick's X at the strafe axis (3) instead of the turn axis (0). `dragon` = current
    // controlled-actor role. With [mouse] dragon_mode = mouse it also turns / pitches the controlled Arokh by the mouse
    // counts of this tick (steerDragon, DragonSteer.h) before the game's controller runs.
    void beforePadMgrUpdate(IGuest& g, bool dragon, bool orderOfTheFlame = false);

    // Delivers ACT:/CMD: bindings and menu input. Returns callbacks that must run on the guest scheduler, in order.
    std::vector<GuestCall> afterPadMgrUpdate(IGuest& g);
    // Delivers ACT:/CMD: bindings independently of the advanced camera and menu hooks.
    std::vector<GuestCall> afterCommandInput(IGuest& g);
    void setMenuMouseProfile(const MenuMouseAddrs& addresses, bool inventoryAvailable);
    void afterMenuInput(IGuest& g);
    // Shared native walk delivery without menu, inventory or arbitrary command hooks.
    void afterMovementInput(IGuest& g);

    // Tell the module that a cursor-driven menu (or the pause menu) is showing: releases the mouse, switches to the
    // [menu_bindings] layer.
    // Thread-safe (atomic). While active: gameplay bindings, mouse look and gameplay mouse buttons are ignored, held
    // gameplay commands are released at the next beginFrame, the mouse is released.
    void setMenuActive(bool active) { menuActive_.store(active); }
    // True while something that needs the mouse cursor is up: a game menu / message box, the inventory or the map (set
    // by the glue). Cut scenes and loading screens use the menu bindings but are NOT a menu context: the mouse stays
    // captured and no cursor is drawn there.
    void setMenuContext(bool ctx) { menuCtx_.store(ctx); }
    bool menuContext() const { return menuCtx_.load(); }
    // Live reconfiguration, callable from any thread (e.g. the settings overlay). Re-parses `path` (created with
    // defaults if missing) on the calling thread; the new bindings / sensitivity / invert / look mode / deadzones are
    // swapped in at the start of the next beginFrame(), i.e. between frames. Capture state (user released / focus lost)
    // and the toggle state are kept; held commands of the old bindings are released. Returns false (config untouched)
    // if the file cannot be read; parse warnings are printed to stderr and returned through *warnings if given.
    bool reloadConfig(const std::string& path, std::string* warnings = nullptr);
    // Same with an already built Config (tests / hosts that parse themselves).
    void reloadConfig(const Config& cfg);
    // Test mode: host input comes from a script (see Script.h) instead of the OS. Returns false if the file is
    // unreadable.
    bool loadScript(const std::string& path, std::string* err);
    bool scripted() const { return scripted_; }
    // Harness only (DRAKAN_INPUT_LIVE): a scripted run also takes the lines appended to `path` while it runs (read up
    // to the last complete line before each frame; see Script.h "Live input"). The file is not created here.
    void setLiveInput(const std::string& path) { livePath_ = path; }
    uint64_t liveApplied() const { return script_.liveApplied(); }
    // EE thread: actual window extent for virtual640x512 scripts, including initHeadless().
    void setScriptClientSize(int width, int height) {
        scriptClientW_ = width;
        scriptClientH_ = height;
    }
    int frameNo() const { return frameNo_; }
    // Display refresh period (s) while presentation is vsync-locked and the engine tick is snapped to whole
    // refreshes, 0 otherwise. While set, each frame takes the mouse motion of a window that advances by whole
    // refreshes (not the jittery host time between beginFrame calls), so a steady sweep turns evenly per frame.
    void setSampleRefresh(double seconds) { sampleRefresh_.store(seconds); }
    // The mouse-motion cutoff for a frame starting at nowUs (steady clock); exposed for tests.
    int64_t mouseCutoffUs(int64_t nowUs);
    void setPlayRun(int n) { playRun_ = n; } // consecutive gameplay frames (for the script's `sync play`)
    // Active GUI screen id, -1 none (the script's `sync screen`).
    void setActiveScreen(int id) { activeScreen_ = id; }
    const ScriptEvents& scriptEvents() const { return scriptEv_; }
    // Window whose client area is clipped / whose cursor is hidden while captured (raw input itself comes from the
    // module's own message-only window). Call after init().
    void setCaptureWindow(void* hwnd);
    bool menuActive() const { return menuActive_.load(); }
    // EE thread: the bound quickload edge at the title, before host-screen input is neutralized.
    bool titleQuickLoadPressed() const { return titleQuickLoad_; }

    // ---- menu mouse (MenuMouse.h, docs/reference/mouse-menus.md) ----
    // Suspends the game input while another UI (the settings overlay) owns the keyboard / mouse / pad: the pad sample
    // is neutral, no ACT:/CMD: presses, no menu mouse. Held-command releases still reach the guest. The game keeps
    // running (menu, music). Thread-safe. Injected taps still apply.
    void setSuspended(bool s);
    // Set before init: releases without camera hooks must retain stick emulation on every reload.
    void setDirectLookAvailable(bool available);
    void setCameraProfile(const CameraProfile& profile);
    bool controlledDragon(IGuest& guest) const;
    bool holdsDragonPitch(uint32_t transform) const { return transform && dragonPitchTransform_.load() == transform; }
    bool suspended() const { return suspended_.load(); }
    // Host screen mode (the modern Tab screen, runtime/gameui): a host UI drawn over a native screen that keeps
    // running. Like suspension for the guest (neutral pad, no bindings, no menu mouse, injected taps still apply),
    // but independent of it, so the F1 overlay can open and close over the host screen. The host screen reads its
    // own input (the overlay's window messages); the native capture / steering hooks keep working. Thread-safe.
    void setHostScreen(bool on);
    // Dismiss a host screen and consume its held buttons until each is released.
    void closeHostScreen();
    bool hostScreen() const { return hostScreen_.load(); }
    // Guest muted (the debug menu, drakan_debug_menu): like suspension for the guest (neutral pad, no mouse look, no
    // bindings; injected taps still apply), but this frame's key, mouse button and gamepad edges stay readable through
    // hostFrame() for the host UI that drives the guest with taps. Thread-safe.
    void setGuestMuted(bool on);
    bool guestMuted() const { return muted_.load(); }
    // The debug fly camera handles motion. PadMgr still receives gameplay button bindings.
    void setDebugFlightInput(DebugFlightInput mode);
    // EE thread: the host input of the current frame while the guest is muted (empty otherwise, or unfocused).
    const FrameInput& hostFrame() const { return hostFrame_; }
    // Any of the above: the guest gets neutral input.
    bool hostOwned() const { return suspended_.load() || hostScreen_.load() || muted_.load(); }
    // Scripted runs (DRAKAN_INPUT_SCRIPT) have no window messages: while hostScreen() is on, the script's key, mouse
    // and pad edges are queued here for the host screen to drain (DIK codes, client pixels, DualShock bits).
    struct HostScreenEvent {
        enum Kind : uint8_t { Key, MouseButton, Cursor, Pad, Wheel } kind = Key;
        int code = 0; // DIK / MouseBtn bit / Pad bit / wheel notches
        bool down = false;
        int x = 0, y = 0, clientW = 0, clientH = 0; // Cursor: client pixels
        bool cursorMoved = false;                   // A new host screen also needs the position of a stationary cursor.
    };
    std::vector<HostScreenEvent> drainHostScreenEvents();
    // The game image inside the client area as last published by setMenuView (client pixels).
    MenuView menuView() const {
        std::lock_guard<std::mutex> lk(viewM_);
        return view_;
    }
    // Rectangle of the game image inside the client area (letterbox / pillarbox / widescreen), client pixels.
    // Thread-safe (present thread).
    void setMenuView(const MenuView& v);
    // True when the host draws the menu cursor itself (overlay layer): the OS cursor is hidden over the window while a
    // menu is open.
    void setOverlayCursorAvailable(bool a) { overlayCursor_.store(a); }
    // Cursor for the overlay: visible only while a menu is open, the mouse is in use and the input is not suspended.
    bool menuCursorVisible() const { return menuCtx_.load() && mm_.cursorVisible() && !hostOwned(); }
    int guiScreenId() const { return mm_.activeScreenId(); }
    // Taps pad buttons (Pad::* bits) for `frames` game frames on top of whatever the user presses (ignores suspension).
    void injectPadTap(uint16_t bits, int frames = 1);
    const MenuMouse& menuMouse() const { return mm_; }
    MenuMouse& menuMouseRw() {
        return mm_;
    } // hotspots / UI sound for the game menu additions (runtime drakan_menus.cpp)
    // Number of config swaps applied so far (tests).
    int configGeneration() const { return cfgGen_.load(); }

    const Config& config() const { return cfg_; }
    Config& mutableConfig() { return cfg_; }
    const FrameInput& frame() const { return frame_; }
    bool captured() const { return frame_.captured; }
    bool freeCombatActive() const { return freeCombatFrame_.load() && !menuActive_.load() && !hostOwned(); }
    // EE thread only: validates Rynn/gameplay before overriding controller combat gates.
    bool freeCombatAllowed(IGuest& g, uint32_t player, uint32_t cam);

private:
    struct AimPitchState {
        uint32_t player = 0, ctx = 0, handle = 0, inner = 0, cam = 0, heading = 0;
        uint32_t flags90 = 0, flags94 = 0, cameraFlags = 0, mode = 0;
        uint32_t target = 0, targetHandle = 0;
        uint32_t vtable = 0, pitchFn = 0, pitchThis = 0;
        bool operator==(const AimPitchState&) const = default;
    };
    bool readAimPitchState(IGuest& g, uint32_t player, AimPitchState& state);
    bool pitchAllowed(IGuest& g, uint32_t player, uint32_t cam);
    bool nativeLookControlActive() const;
    float pitchViewGain(IGuest& g, uint32_t player, uint32_t cam) const;
    bool bowHoldAim() const { return cfg_.bowHoldAim && !cfg_.bowAimNative; } // hold LMB to aim, release to shoot
    void bowAimFrame(); // beginFrame, m_ held: when LMB is bound to Attack, hold to aim and release to fire
    void updateMouseBowSight(IGuest& g); // m_ held, after native pad commands
    bool bowLmbIsAttack() const;
    uint16_t bowAttackButton_ = 0; // m_ held: native Attack button while a bow is ready for mouse aiming
    std::atomic<bool> bowAiming_{false}, bowSightOpen_{false};
    bool bowSightCrosshair(IGuest& g) const; // m_ held: the native first-person bow sight is open in gameplay
    int bowChannelFrames_ = 0;      // frames after a release in which the attack start may take the torso channel
    int bowDrawRelease_ = 0;        // frames the frozen draw still waits for the release tap's native attack
    bool bowReleaseTapped_ = false; // bowAimFrame sent the release tap (false: the aim was cancelled without a shot)
    bool bowDrawActive_ = false;    // the held draw's stance is on the torso channel
    uint32_t bowDrawPlayer_ = 0, bowHoldClip_ = 0; // the stance clip the last draw started
    uint32_t bowTorsoChannel(IGuest& g, uint32_t player);
    // The held draw decides under m_ (bowDrawFrame) and plays clips after m_ is released (runBowDrawAction): the
    // motion setter is not a leaf function, and a hook it reaches that takes m_ again would deadlock the EE thread.
    enum class BowDrawAct { None, Start, HandBack };
    struct BowDrawAction {
        BowDrawAct act = BowDrawAct::None;
        uint32_t player = 0;
    };
    BowDrawAction bowDrawFrame(IGuest& g, uint32_t player, bool want); // m_ held
    BowDrawAction updateBowAimLocked(IGuest& g);                       // m_ held
    void runBowDrawAction(IGuest& g, const BowDrawAction& a);          // m_ NOT held
    // Over-the-shoulder view while aiming (afterCameraFollow): the shift applied to the camera transform after the
    // last native tick, the position it produced (taken back out only if nothing else moved the camera since) and
    // the eased amount 0..1.
    // The carry and the native target (input/CameraCarry.h): camera ticks counted, and the target the native tick
    // reported with the tick it came in.
    int cameraTick_ = 0, cameraTargetTick_ = -100;
    float cameraTarget_[3] = {};
    uint32_t bowShiftCam_ = 0, bowShiftObj_ = 0;
    float bowShift_[3] = {}, bowShiftPos_[3] = {}, bowShiftAmount_ = 0;
    bool bowShiftApplied_ = false;
    void bowShoulderUndo(IGuest& g, uint32_t cam); // m_ held: takes the last shift back out before a native tick
    bool bowAimedLaunch_ = false;                  // beforeBowLaunch pointed the arrow; consumed by bowAutoTarget
    int bowShotFrames_ = 0; // frames during which a launch belongs to a shot released from the aim
    bool bowZoomActive_ = false;
    uint32_t bowZoomCam_ = 0;
    float bowZoomNative_ = 0, bowZoomTarget_ = 0;
    uint32_t bowSightJumpPlayer_ = 0;
    uint32_t bowSightLocomotionPlayer_ = 0, bowSightLocomotionMotion_ = 0;
    void releaseBowSightLocomotion(IGuest& g, uint32_t player);    // m_ held
    uint32_t ootfBowSightCamera(IGuest& g, uint32_t player) const; // m_ held
    bool plainPitchBranch(IGuest& g, uint32_t player, uint32_t cam) const;
    bool followOwned_ = false; // cam+0x210 of followCam_ is ours; followNative_ is the game's value
    int followBailTicks_ = 0;
    uint32_t followCam_ = 0;
    float followNative_ = 0;
    std::atomic<double> sampleRefresh_{0.0};
    int64_t mouseCutoff_ = 0, lastFrameUs_ = 0;
    bool orbitValid_ = false;
    uint32_t orbitCam_ = 0;
    float orbitHeading_ = 0; // Rynn's ground-plane heading at the previous camera tick
    float orbitPitch_ = 0;   // cam+0x84 at the previous camera tick
    AimPitchState aimPitchState_, savedAimPitchState_;
    bool aimPitchOwned_ = false, aimPitchSaved_ = false;
    float savedAimPitch_ = 0;
    void finishFrame();
    bool directLookAvailable_ = true;
    CameraProfile camera_;
    bool cameraProfileSet_ = false;
    void applyCameraProfile();
    void updateWalkCommand(IGuest& g);
    std::vector<GuestCall> dispatchCommands(IGuest& g);
    void applyPendingConfig(); // takes m_
    void applyPendingLocked();
    std::mutex m_; // guest hooks may run on different EE host threads
    Config cfg_;
    struct BowAimProfile {
        uint32_t resource;
        float cone, range;
    };
    std::vector<BowAimProfile> bowAimProfiles_;
    bool mouseKeyboardOwner_ = true;
    std::atomic<int> externalCapture_{-1};
    std::atomic<bool> freeCombatFrame_{false};
    InputAccumulator acc_;
    std::unique_ptr<HostInput> host_;
    FrameInput frame_;
    PadSynthState ps_;
    DebugFlightInput debugFlightInput_ = DebugFlightInput::None; // m_ held
    bool walkHeld_ = false, walkLatched_ = false, walkActive_ = false;
    bool walkCommandSent_ = false;
    CommandTracker tracker_;
    std::vector<CommandEvent> pending_;
    std::atomic<bool> menuActive_{false};
    std::atomic<bool> menuCtx_{false};
    bool modeFlagSaved_ = false;
    uint32_t modeFlagValue_ = 0;
    bool dragon_ = false; // controlled-actor role reported through beforePadMgrUpdate
    bool dragonTrace_ = false;
    DragonSteer dragonSteer_; // dragon_mode = mouse: counts not yet turned into Arokh's heading / pitch
    std::atomic<uint32_t> dragonPitchTransform_{0};
    // While a scene has control, block mounted gameplay input and mask the on-foot Attack button.
    bool sceneHeld_ = false;
    uint16_t sceneHeldButtons_ = 0;
    bool sceneBlocksControl(IGuest& g, bool dragon) const;
    void steerDragon(IGuest& g, bool dragon);
    void restorePadMapping(IGuest& g);
    void carryDragonCamera(IGuest& g, uint32_t ctx, uint32_t dragon, const float m[9], float yaw, float pitch,
                           bool grounded);
    bool meleeDirections_ = false; // current native Rynn has a drawn melee weapon, no bow or summon
    PadSchemeButtons padScheme_;   // the live scheme's Attack / Crouch buttons on foot (none on Arokh)
    uint64_t meleeIdentity_ = 0;   // current player/weapon; changing either cancels a buffered attack
    bool strafeActive_ = false;
    int32_t strafeOrigAxis_ = 0;
    uint32_t strafeOrigScale_ = 0;
    struct StickMapping {
        uint32_t axis, scale;
        bool operator==(const StickMapping&) const = default;
    };
    struct ScopedStickMapping {
        uint32_t record = 0;
        StickMapping native{}, applied{};
    };
    ScopedStickMapping padMapping_[2]{};
    bool padTwinStickActive_ = false;
    std::atomic<bool> suspended_{false};
    std::atomic<bool> hostScreen_{false};
    std::atomic<bool> muted_{false};
    struct HostButtons {
        std::bitset<256> keys;
        uint16_t pad = 0;
        uint8_t mouse = 0;
    };
    HostButtons hostHeldButtons_, consumedHostButtons_;
    FrameInput hostFrame_;
    void releaseOwnedInputLocked();
    std::mutex hostEvM_;
    std::vector<HostScreenEvent> hostEv_;
    uint16_t hostPadPrev_ = 0;
    int hostCursorX_ = -1, hostCursorY_ = -1;
    void queueHostScreenEvents(const FrameInput& f);
    std::atomic<bool> overlayCursor_{false};
    void updateMenuMouse(IGuest& g);
    bool menuMouseProfileSet_ = false;
    bool inventoryMouseAvailable_ = true;
    MenuMouse mm_;
    mutable std::mutex viewM_;
    MenuView view_;
    std::mutex tapM_;
    struct Tap {
        uint16_t bits;
        int left;
    };
    std::vector<Tap> taps_;
    uint16_t tapNow_ = 0;
    std::mutex pendM_;
    std::unique_ptr<Config> pending_cfg_;
    std::atomic<bool> hasPending_{false};
    std::atomic<int> cfgGen_{0};
    bool userReleased_ = false;
    bool focusLost_ = false;
    uint8_t suppressedMouseButtons_ = 0; // consumed clicks stay hidden from gameplay until physical release
    bool layerIsMenu_ = false;
    bool inputWasSuspended_ = false;
    bool titleQuickLoad_ = false;
    bool inputWasCaptured_ = false;
    int pendingDx_ = 0, pendingDy_ = 0;
    bool padReady_ = false;
    bool inventoryBack_ = false; // a bound START is sent as SELECT (inventory "back") until its keys are released
    uint8_t padSample_[32] = {};
    InputScript script_;
    ScriptEvents scriptEv_;
    bool scripted_ = false;
    std::string livePath_;
    uint64_t liveOffset_ = 0;
    void pollLiveInput();
    int frameNo_ = 0;
    std::chrono::steady_clock::time_point lastFrameAt_{}; // host time of the previous beginFrame()
    bool haveFrameAt_ = false;
    int playRun_ = 0;
    int activeScreen_ = -1;
    int scriptClientW_ = 0, scriptClientH_ = 0;
    uint32_t mouseBowCamera_ = 0; // sight opened while RMB was held
    bool mouseBowClosePulse_ = false;
};

// ---- Process-wide convenience wrappers (one global module) --------------------------------------------------------
bool init(void* hwnd, const char* configPath);
void shutdown();
bool onWindowMessage(void* hwnd, unsigned msg, uintptr_t wParam, intptr_t lParam, intptr_t* result);
void beginFrame();
bool fillPadSample(int port, int slot, uint8_t out[32]);
bool afterCameraUpdateLook(IGuest& g, uint32_t playerAddr, uint32_t limitsAddr, bool dragonMode);
void beforeCameraUpdateLook(IGuest& g, bool dragonMode, uint32_t playerAddr = 0);
void beforePadMgrUpdate(IGuest& g, bool dragon, bool orderOfTheFlame);
void beforeCameraFollow(IGuest& g, uint32_t cam);
void noteCameraTarget(const float target[3]);
void afterCameraFollow(IGuest& g, uint32_t cam);
void updateBowAim(IGuest& g);
void beforeBowLaunch(IGuest& g, uint32_t bow);
// After the player's "no arrows" handler 0x2113b8 (a0 = player): true when it left a bow shot running (bow out, attack
// +0x94 bit 0x80, bow shot +0xab0 bit 0x200000) that nothing ends any more; the caller ends it natively (0x305460).
// Any input mode (src/BowAim.cpp).
bool bowAttackLeftWithoutArrows(IGuest& g, uint32_t player, const CameraLayout& camera, uint32_t motionFlags);
void setMenuActive(bool active);
bool reloadConfig(const char* path); // see InputModule::reloadConfig
InputModule& module();
// Directory of the running executable with trailing separator, UTF-8 ("" if unknown). Open files under it through
// drakan::common::pathFromUtf8 (common/Path.h), not as a narrow std::string (the ANSI code page on Windows).
std::string exeDirectory();

} // namespace drakan_input
