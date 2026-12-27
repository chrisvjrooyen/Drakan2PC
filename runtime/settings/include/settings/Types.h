// Settings data model (platform free, std only). Field names mirror drakan.ini / drakan_input.ini keys.
#pragma once
#include <array>
#include <string>
#include <vector>

namespace dsettings {

enum class WindowMode { Windowed, Borderless, Exclusive };
enum class Aspect {
    Ratio4x3,
    Ratio16x9,
    Native,
    Stretch,
    Ratio21x9,
    Auto
}; // ini: 4:3 | 16:9 | native | stretch | 21:9 | auto (= window aspect)
enum class Deinterlace { Weave, Bob, Blend };
enum class TexFilter { Game, Point, Bilinear };
enum class LookMode { Direct, Stick };
// ini [general] ui_prompts. Auto = the controller in use, the keyboard without one; Ps2 = the game's own pictures;
// Custom = the player's labels ([gamepad] icon_* in drakan_input.ini); the others are the sets of ControllerIcons.h.
enum class PromptStyle { Keyboard, Auto, Ps2, Ps3, Ps4, Ps5, Xbox, Xbox360, Switch, Stadia, Steam, Custom };
enum class UiFont { Builtin, Game, Custom };
UiFont uiFontFromName(const std::string& name);
void setActiveUiFont(UiFont font);
UiFont activeUiFont();
enum class InventoryScreen { Native, Modern }; // ini [general] inventory_screen = native | modern
enum class PauseMenu { Native, Modern };       // ini [general] pause_menu = native | modern
enum class SaveMenu { Native, Modern };        // ini [general] save_menu = native | modern
enum class TitleMenu { Native, Modern };       // ini [general] title_menu = native | modern

// [video] frame_limit = auto: VideoSettings::frameLimit holds this value.
inline constexpr int kFrameLimitAuto = -1;

struct VideoSettings {
    // ---- keys that exist in drakan.ini today ----
    WindowMode windowMode = WindowMode::Windowed; // fullscreen=0/1 (+ window_mode, see README)
    int windowWidth = 1280, windowHeight = 960;   // window_width / window_height
    bool scaleAuto = true;                        // scale = auto | 1..8
    int scale = 3;                                // used when !scaleAuto
#if defined(__ANDROID__)
    Aspect aspect = Aspect::Auto;
#else
    Aspect aspect = Aspect::Ratio4x3;
#endif
    float fieldOfView = 80.0f; // fov: horizontal degrees at 4:3; wider aspects extend horizontally
    bool vsync = true;
    TexFilter filter = TexFilter::Game;
    Deinterlace deinterlace = Deinterlace::Weave;
    bool flickerFilter = false;
#if defined(__ANDROID__)
    bool sharpPresent = false;
#else
    bool sharpPresent = true;
#endif
    float brightness = 1.0f; // brightness: 0.5 .. 1.5 multiplier of the game picture (1 = original); live
    float contrast = 1.0f;   // contrast: 0.5 .. 1.5 around mid-gray (1 = original); live
    // ---- new keys (added to drakan.ini by this library; the runtime owner / gs owner consumes them) ----
    int worldRate = 0;               // world_rate: 0 = uncapped (default), 30 original, 60 capped (restart required)
    std::string renderer = "webgpu"; // renderer: webgpu (default) | vulkan | d3d11 (Windows) | sw (restart required)
    // frame_limit: presentation fps cap, 0 = off, kFrameLimitAuto (ini "auto", the default) = the display refresh while
    // vsync is off and no cap with vsync on; does not raise the world update rate
    int frameLimit = kFrameLimitAuto;
    // hardware_texture_filter: the bilinear taps of texture filtering by the texture unit (0 = by the shader as before)
    bool hardwareTextureFilter = true;
    int anisotropic = 16;                         // anisotropic: 1 (off) 2 4 8 16
    int textureUpscale = 0;                       // texture_upscale: 0 (auto) 1 (off) 2 4
    std::string textureUpscaleFilter = "default"; // texture_upscale_filter: names come from HostCaps
    float mipBias = 0.0f;                         // mip_bias: numeric override, -2..+2 in the menu
    bool mipBiasAuto = true;                      // mip_bias = auto: renderer follows the internal resolution
    bool hdTextures = true;                       // hd_textures: use replacement textures from overrides/
    bool textureDump = false;                     // texture_dump: write decoded textures to disk
    bool terrainDetail = false;          // terrain_detail: world-space detail and breakup on the ground and mountains
    bool terrainCliffs = false;          // terrain_cliffs: steep terrain faces sample their texture from the side
    float terrainDetailStrength = 1.0f;  // terrain_detail_strength: 0.25 .. 2 (1 = default)
    std::string materialDetail = "off";  // material_detail: off | hard | all (relief from the material maps)
    float materialDetailStrength = 1.0f; // material_detail_strength: 0.25 .. 2 (1 = default)
    float materialSpecular = 0.0f;       // material_specular: 0 .. 1 highlight on smooth materials
    float hudScale = 0.0f;           // hud_scale: 0 = auto (by output size), else 0.5 .. 1.5 (1 = original 4:3 size)
    bool hudAspectCorrect = true;    // hud_aspect_correct: HUD / menu sprites keep their 4:3 proportions in widescreen
    bool smoothMenuHighlight = true; // smooth_menu_highlight: soften the fire-automaton highlight of the menu entries
    int showFps = 0;                 // show_fps: 0 off, 1 simple, 2 detailed (F2 cycles it for the session)
    std::string fpsPosition = "top-left"; // fps_position: top-left | top-right | bottom-left | bottom-right
    std::string upscaler = "auto";        // upscaler: auto | dlss | fsr (who upscales: NVIDIA DLSS or AMD FSR)
    std::string dlss = "off"; // dlss: off | dlaa | quality | balanced | performance (quality mode of the upscaler,
                              // applied to the 3D world only; the HUD stays native)
    std::string dlssPreset = "auto"; // dlss_preset: auto | j | k | l | m (transformer model presets of the DLSS SDK;
                                     // auto = the SDK default for the mode)
    float dlssSharpness = 0.0f;      // dlss_sharpness: 0 .. 1 optional post sharpen of the upscaled 3D image
    // Frame generation: images made between the game's own by the graphics card (NVIDIA DLSS or AMD FSR).
    std::string frameGeneration = "off"; // frame_generation: off | 2x | 3x | 4x
    std::string frameGenerator = "auto"; // frame_generator: auto | dlss | fsr
    std::string reflex = "off";          // reflex: off | on | boost (NVIDIA's low latency mode while DLSS generates)
    bool modernWater = false;
    bool rayReflections = false;
    std::string ambientOcclusion = "off";
    bool rayShadows = false;
    bool rayGlobalIllumination = false;
    bool polyNearClip = true; // poly_near_clip: clip effect polygons at the camera (fixes streaks and flashes)
    // foliage_wind: off | grass (grass, flowers and ferns bend) | all (also the leaves of trees; trunks stay still) |
    // classic (the first version: whole trees lean). Old ini values 1 / on read as all.
    std::string foliageWind = "off";
    float foliageWindStrength = 1.0f; // foliage_wind_strength: 0.25 .. 2
    // lod_distance: characters keep their detailed model this many times further out, 1 (original) .. 8
    float lodDistance = 4.0f;
    // draw_distance: objects with an own draw distance are drawn this many times further out, 1 (original) .. 4
    float drawDistance = 1.0f;
    // draw_distance_taper: the factor stops at 70,000 units and large props keep their own distance
    bool drawDistanceTaper = true;
    // vertex_processing: cpu (the original path) | gpu | auto (default); all give the same picture
    std::string vertexProcessing = "auto";
    // terrain_distance: the ground keeps its textures this many times further out, 1 (original) .. 4
    float terrainDistance = 1.0f;
    // view_distance: the world is drawn and its distance fog ends this many times further out, 1 (original) .. 3
    float viewDistance = 1.0f;
    // far_scenery: with view_distance above 1, also draw the layers the level lists from nearby places (no edge)
    bool farScenery = true;
    bool dlssNeural = false; // dlss_neural: DLSS 5 neural rendering, independent of Super Resolution
    std::string dlssNeuralResolution = "output"; // dlss_neural_resolution: output | render | half (the finished 3D
                                                 // picture, the reduced one before SR, half size + only its change)
    float dlssNeuralStrength = 1.0f;             // dlss_neural_strength: 0.1 .. 1, how much of its picture is shown
    bool dlssNeuralKeepColors = true;            // dlss_neural_keep_colors: use only the brightness of its picture
    std::string dlssNeuralStyle = "natural";     // dlss_neural_style: natural | standard | cinematic
    bool operator==(const VideoSettings&) const = default;
};

struct AudioSettings {
    bool enabled = true;
    int volume = 100;                           // percent, 0..200
    int voiceVolume = 100, effectsVolume = 100; // percent, 0..100
    std::string device = "default";             // "default" or part of a device name
    bool operator==(const AudioSettings&) const = default;
};

struct GeneralSettings {
    bool skipMemcardWarning = true;
    bool skipIntroVideos = false; // skip_intro_videos: the startup logo movie (restart)
    // cpu_affinity: which logical processors the game may use: auto | cores:<n> | 0x<hex mask> (restart).
    std::string cpuAffinity = "auto";
    PromptStyle prompts = PromptStyle::Keyboard; // ui_prompts
    std::string language = "english";            // language: english | french | german | italian | spanish (restart)
    float uiScale = 0.0f;                        // settings_ui_scale: 0 = auto (by window height), else 0.75 .. 2.5
    float modernTextScale = 1.0f;                // modern UI font sizes, independent of the F1 layout scale
    std::string uiFont = "builtin";
    std::string uiFontPath;
    // inventory_screen: the Tab screen. native = the original screen; modern = the host-drawn full-screen menu
    // (runtime/gameui, drawn by the overlay; applied live through ISettingsHost::applyGeneral).
    InventoryScreen inventoryScreen = InventoryScreen::Native;
    // pause_menu: the Esc menu. native = the game's pause page; modern = the host-drawn pause screen (gameui
    // PauseScreen; Save, Load, Options and Quit still open the game's own screens). Applies from the next Esc.
    PauseMenu pauseMenu = PauseMenu::Native;
    bool showIssueReporting = true;
    // dual_wield: a second one-handed weapon goes to Rynn's left hand (the shield slot); attacks alternate hands
    // Applied live through ISettingsHost::applyGeneral; disabling stows the off-hand on the next game update.
    bool dualWield = false;
    // debug_menu: F3 opens the engine's own developer debug menu (cheats, teleport, render and profiling switches) in
    // play. Applied live through ISettingsHost::applyGeneral.
    bool debugMenu = false;
    bool ootfDebugGold = false;
    // save_menu: the Save Game / Load Game screens. native = the game's slot grid (with the PC pager and previews);
    // modern = the host-drawn slot browser (gameui SaveLoadScreen). Not wired into the game yet.
    SaveMenu saveMenu = SaveMenu::Native;
    // title_menu: the title (main) menu. native = the game's menu; modern = the host-drawn main menu over the title
    // art (gameui TitleScreen). Not wired into the game yet.
    TitleMenu titleMenu = TitleMenu::Native;
    bool operator==(const GeneralSettings&) const = default;
};

// One line of [bindings] / [menu_bindings]:  <source> = <action> [| <action> ...]
struct BindingLine {
    std::string source;               // upper-case input name: W, SPACE, LCONTROL, MOUSE1, WHEELUP ...
    std::vector<std::string> actions; // upper-case action tokens: TRIANGLE, LSTICK_UP, ACT:0x02 ...
    int docLine = -1;                 // line index in the loaded ini (-1 = new)
    bool operator==(const BindingLine& o) const { return source == o.source && actions == o.actions; }
};
struct BindingLayer {
    std::vector<BindingLine> lines;
    bool operator==(const BindingLayer& o) const { return lines == o.lines; }

    // ---- editing helpers (action-centric view of the source-centric file) ----
    std::vector<std::string> sourcesFor(const std::string& action) const; // in file order
    void bind(const std::string& action,
              const std::string& source); // appends action to the source's line (new line when needed)
    void unbind(const std::string& action, const std::string& source);
    void clearAction(const std::string& action);
    // Removes `source` from every action (used by "steal this key").
    void clearSource(const std::string& source);
    std::vector<std::string> actionsFor(const std::string& source) const;
};

struct ControlSettings {
    bool freeCombat = true;                 // [mouse] free_combat: unrestricted combat mouse, no target lock
    bool bowAimModern = false;              // [mouse] bow_aim = modern (hold to aim, release to shoot)
    bool bowAimNative = false;              // [mouse] bow_aim = native: the original PS2 bow (default ootf)
    LookMode lookMode = LookMode::Direct;   // [general] look_mode
    bool captureMouse = true;               // [general] capture_mouse
    bool releaseOnEsc = false;              // [general] release_on_esc
    std::string toggleKey = "F10";          // [general] toggle_key (NONE = disabled)
    float sensX = 0.0020f, sensY = 0.0020f; // [mouse] sensitivity_x / sensitivity_y (radians per count)
    float cameraFollow = 5.0f; // [mouse] camera_follow (1/s the camera travel eases behind Rynn; 0 = original)
    bool invertX = false, invertY = false; // [mouse] invert_x / invert_y
    float walkScale = 0.5f;                // [keyboard] walk_scale
    bool toggleRun = false;                // [keyboard] toggle_run
    bool strafeKeys =
        true; // [keyboard] strafe (A / D strafe like Order of the Flame; off = the game's stock mapping, A / D turn)
    bool inventoryMouse =
        true;                 // [menu] inventory_mouse (inventory / map: pointer steps the selection, wheel = sections)
    bool pitchPersist = true; // [mouse] pitch_persist (camera pitch stays where the mouse left it)
    std::string dragonMode = "mouse"; // [mouse] dragon_mode: mouse (the mouse steers Arokh directly) | stick
    float dragonScale = 1.0f;         // [mouse] dragon_sensitivity (x sensitivity_x / _y while steering Arokh)
    float dragonSmoothing = 0.0f;     // [mouse] dragon_smoothing (ms; 0 = raw)
    bool dragonCameraCarry = true;    // [mouse] dragon_camera_carry (the view turns with Arokh's mouse turns at once)
    bool dragonStrafe = true;         // [keyboard] dragon_strafe (A / D strafe Arokh, any dragon_mode)
    bool curveCompensation = true;    // [keyboard] curve_compensation
    std::string directionalAttack = "modifier";    // [keyboard] directional_attack: modifier | tap | always | off
    bool gamepadEnabled = true;                    // [gamepad] enabled
    float gamepadDeadzone = 0.15f;                 // [gamepad] deadzone
    std::string gamepadLayout = "auto";            // [gamepad] layout: auto | native | twin_stick
    std::string debugMenuCombo = "L3+R3";          // [gamepad] debug_menu_combo (held 0.5 s: debug menu; NONE = off)
    std::string padDirectionalAttack = "modifier"; // [gamepad] directional_attack: modifier | tap | always | off
    std::string padDirectionalModifier = "L2";     // [gamepad] directional_modifier (button combination; NONE = off)
    bool padStickCrouch = true;                    // [gamepad] stick_click_crouch (L3 = Crouch on foot)
    bool padQuickBarStick = true;                  // [gamepad] quick_bar_stick (right stick steps the held bar)
    // [gamepad] icon_bottom .. icon_start (drakan_input::PadIconSlot order): button labels, auto = as detected
    std::array<std::string, 10> padIcons = {"auto", "auto", "auto", "auto", "auto",
                                            "auto", "auto", "auto", "auto", "auto"};
    BindingLayer game; // [bindings]
    BindingLayer menu; // [menu_bindings]
    bool operator==(const ControlSettings&) const = default;
};

struct SubtitleSettings {
    bool narration = true; // [subtitles] narration: intro / outro narration subtitles (SRT files in subtitles/)
    float size = 0.0f;     // [subtitles] size: 0 = auto (by window height), else 0.5 .. 3.0
    float dialogueScale = 1.0f;
    bool operator==(const SubtitleSettings&) const = default;
};

struct Settings {
    VideoSettings video;
    SubtitleSettings subtitles;
    AudioSettings audio;
    GeneralSettings general;
    ControlSettings controls;
    bool operator==(const Settings&) const = default;
};

// ---- string <-> enum helpers (ini spelling) ----
const char* toIni(WindowMode);
const char* toIni(Aspect);
const char* toIni(Deinterlace);
const char* toIni(TexFilter);
const char* toIni(LookMode);
const char* toIni(PromptStyle);
// The Button prompts style the menus draw their glyphs in right now (the host sets it at start-up and when the setting
// changes; it does not need a restart for the menus, only the game's own text does).
void setActivePromptStyle(PromptStyle);
PromptStyle activePromptStyle();
const char* toIni(InventoryScreen);
const char* toIni(PauseMenu);
const char* toIni(SaveMenu);
const char* toIni(TitleMenu);

} // namespace dsettings
