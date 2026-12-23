#include "settings/Store.h"
#include "settings/Bindings.h"

#include "common/Text.h"
#include "input/IniSchema.h"

#include <atomic>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace dsettings {

std::string ISettingsHost::defaultInputIni() const {
    return builtinDefaultInputIni();
}

// ---- enum helpers
// ----------------------------------------------------------------------------------------------------
const char* toIni(WindowMode m) {
    switch (m) {
        case WindowMode::Windowed:
            return "windowed";
        case WindowMode::Borderless:
            return "borderless";
        default:
            return "exclusive";
    }
}
const char* toIni(Aspect a) {
    switch (a) {
        case Aspect::Ratio4x3:
            return "4:3";
        case Aspect::Ratio16x9:
            return "16:9";
        case Aspect::Native:
            return "native";
        case Aspect::Ratio21x9:
            return "21:9";
        case Aspect::Auto:
            return "auto";
        default:
            return "stretch";
    }
}
const char* toIni(Deinterlace d) {
    switch (d) {
        case Deinterlace::Weave:
            return "weave";
        case Deinterlace::Bob:
            return "bob";
        default:
            return "blend";
    }
}
const char* toIni(TexFilter f) {
    switch (f) {
        case TexFilter::Game:
            return "game";
        case TexFilter::Point:
            return "point";
        default:
            return "bilinear";
    }
}
const char* toIni(LookMode m) {
    return m == LookMode::Direct ? "direct" : "stick";
}
namespace {
// In the order of PromptStyle.
constexpr const char* kPromptStyles[] = {"keyboard", "auto",    "ps2",    "ps3",    "ps4",   "ps5",
                                         "xbox",     "xbox360", "switch", "stadia", "steam", "custom"};
static_assert(std::size(kPromptStyles) == static_cast<size_t>(PromptStyle::Custom) + 1);
} // namespace
const char* toIni(PromptStyle p) {
    return kPromptStyles[static_cast<size_t>(p)];
}
namespace {
std::atomic<int> g_activePromptStyle{static_cast<int>(PromptStyle::Keyboard)};
std::atomic<UiFont> g_activeUiFont{UiFont::Builtin};
} // namespace
UiFont uiFontFromName(const std::string& name) {
    if (name == "game")
        return UiFont::Game;
    if (name == "custom")
        return UiFont::Custom;
    return UiFont::Builtin;
}
void setActiveUiFont(UiFont font) {
    g_activeUiFont.store(font);
}
UiFont activeUiFont() {
    return g_activeUiFont.load();
}
void setActivePromptStyle(PromptStyle s) {
    g_activePromptStyle.store(static_cast<int>(s));
}
PromptStyle activePromptStyle() {
    return static_cast<PromptStyle>(g_activePromptStyle.load());
}
const char* toIni(InventoryScreen s) {
    return s == InventoryScreen::Modern ? "modern" : "native";
}
const char* toIni(PauseMenu s) {
    return s == PauseMenu::Modern ? "modern" : "native";
}
const char* toIni(SaveMenu s) {
    return s == SaveMenu::Modern ? "modern" : "native";
}
const char* toIni(TitleMenu s) {
    return s == TitleMenu::Modern ? "modern" : "native";
}

namespace {

namespace inputini = drakan_input::ini;
using drakan::common::trim;
std::string lower(std::string s) {
    return drakan::common::asciiLower(std::move(s));
}
std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}
std::string b2s(bool b) {
    return b ? "1" : "0";
}
bool s2b(const std::string& v, bool& out) {
    std::string u = lower(trim(v));
    if (u == "1" || u == "true" || u == "yes" || u == "on") {
        out = true;
        return true;
    }
    if (u == "0" || u == "false" || u == "no" || u == "off") {
        out = false;
        return true;
    }
    return false;
}
// Out-of-range and non-finite values are rejected (the key keeps its default) rather than saturated.
bool s2i(const std::string& v, int& out) {
    char* e = nullptr;
    errno = 0;
    long n = std::strtol(v.c_str(), &e, 0);
    if (!e || e == v.c_str() || *e || errno == ERANGE || n < INT_MIN || n > INT_MAX)
        return false;
    out = static_cast<int>(n);
    return true;
}
bool s2f(const std::string& v, float& out) {
    char* e = nullptr;
    errno = 0;
    float f = std::strtof(v.c_str(), &e);
    if (!e || e == v.c_str() || *e || errno == ERANGE || !std::isfinite(f))
        return false;
    out = f;
    return true;
}

struct Field {
    const char* section;
    const char* key;
    bool input; // true: drakan_input.ini, false: drakan.ini
    std::string (*get)(const Settings&);
    void (*set)(Settings&, const std::string&);
    const char* comment; // written above a key that did not exist yet
};

#define GETB(expr) [](const Settings& s) { return b2s(s.expr); }
#define SETB(expr)                                                                                                     \
    [](Settings& s, const std::string& v) {                                                                            \
        bool b;                                                                                                        \
        if (s2b(v, b))                                                                                                 \
            s.expr = b;                                                                                                \
    }
#define GETI(expr) [](const Settings& s) { return std::to_string(s.expr); }
#define SETI(expr)                                                                                                     \
    [](Settings& s, const std::string& v) {                                                                            \
        int n;                                                                                                         \
        if (s2i(v, n))                                                                                                 \
            s.expr = n;                                                                                                \
    }
#define GETF(expr, f) [](const Settings& s) { return fmt(f, s.expr); }
#define SETF(expr)                                                                                                     \
    [](Settings& s, const std::string& v) {                                                                            \
        float x;                                                                                                       \
        if (s2f(v, x))                                                                                                 \
            s.expr = x;                                                                                                \
    }
#define GETS(expr) [](const Settings& s) { return s.expr; }
#define SETS(expr) [](Settings& s, const std::string& v) { s.expr = v; }

const std::vector<Field>& fields() {
    static const std::vector<Field> f = {
        // ---------------- drakan.ini ----------------
        {"general", "skip_memcard_warning", false, GETB(general.skipMemcardWarning), SETB(general.skipMemcardWarning),
         nullptr},
        {"general", "skip_intro_videos", false, GETB(general.skipIntroVideos), SETB(general.skipIntroVideos), nullptr},
        {"general", "ui_prompts", false, [](const Settings& s) { return std::string(toIni(s.general.prompts)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             for (size_t i = 0; i < std::size(kPromptStyles); ++i)
                 if (u == kPromptStyles[i])
                     s.general.prompts = static_cast<PromptStyle>(i);
         },
         "keyboard = key/mouse prompts in the game's text, auto = the icons of the controller found at start (keyboard "
         "without one), ps2 = original PlayStation 2 button pictures, or a controller's icons: ps3 | ps4 | ps5 | xbox | "
         "xbox360 | switch | stadia | steam, custom = your own labels (drakan_input.ini [gamepad] icon_*) (restart)"},
        {"general", "cpu_affinity", false, GETS(general.cpuAffinity),
         [](Settings& s, const std::string& v) {
             const std::string t = lower(trim(v));
             s.general.cpuAffinity = t.empty() ? "auto" : t;
         },
         "auto | cores:<n> | a hex mask such as 0xFFF: which logical processors the game may use (restart)"},
        {"general", "language", false, GETS(general.language),
         [](Settings& s, const std::string& v) { s.general.language = lower(trim(v)); },
         "english | french | german | italian | spanish: which disc language tree to load (restart)"},
        {"general", "settings_ui_scale", false,
         [](const Settings& s) {
             return s.general.uiScale <= 0.0f ? std::string("auto") : fmt("%.2f", s.general.uiScale);
         },
         [](Settings& s, const std::string& v) {
             float x;
             if (lower(trim(v)) == "auto")
                 s.general.uiScale = 0.0f;
             else if (s2f(v, x))
                 s.general.uiScale = x;
         },
         "size of the F1 settings menu: auto (by window height) or 0.75 .. 2.5"},
        {"general", "modern_text_scale", false, GETF(general.modernTextScale, "%.2f"),
         [](Settings& s, const std::string& v) {
             float x;
             if (s2f(v, x))
                 s.general.modernTextScale = std::clamp(x, 0.75f, 1.4f);
         },
         "text size in modern menus and HUD: 0.75 .. 1.40"},
        {"general", "ui_font", false, GETS(general.uiFont),
         [](Settings& s, const std::string& v) {
             const std::string name = lower(trim(v));
             s.general.uiFont = name == "game" || name == "custom" ? name : "builtin";
         },
         "host UI font: builtin | game | custom"},
        {"general", "ui_font_path", false, GETS(general.uiFontPath),
         [](Settings& s, const std::string& v) { s.general.uiFontPath = trim(v); },
         "TrueType file for ui_font = custom, relative to drakan.ini or an absolute path"},
        {"general", "inventory_screen", false,
         [](const Settings& s) { return std::string(toIni(s.general.inventoryScreen)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "native")
                 s.general.inventoryScreen = InventoryScreen::Native;
             else if (u == "modern")
                 s.general.inventoryScreen = InventoryScreen::Modern;
         },
         "native = the original Tab screen, modern = the full-screen PC inventory over the live world"},
        {"general", "pause_menu", false, [](const Settings& s) { return std::string(toIni(s.general.pauseMenu)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "native")
                 s.general.pauseMenu = PauseMenu::Native;
             else if (u == "modern")
                 s.general.pauseMenu = PauseMenu::Modern;
         },
         "native = the game's own pause menu, modern = the PC pause menu over the dimmed world (env "
         "DRAKAN_PAUSE_MENU)"},
        {"general", "show_issue_reporting", false, GETB(general.showIssueReporting), SETB(general.showIssueReporting),
         "1 = show Report an Issue in the PC menus"},
        {"general", "dual_wield", false, GETB(general.dualWield), SETB(general.dualWield),
         "1 = a second one-handed weapon goes to Rynn's left hand and strikes with the right hand's attacks (env "
         "DRAKAN_DUAL_WIELD)"},
        {"general", "debug_menu", false, GETB(general.debugMenu), SETB(general.debugMenu),
         "1 = F3 opens the game's developer debug menu during play (cheats, teleport, render switches); 0 = off (env "
         "DRAKAN_DEBUG_MENU)"},
        {"general", "ootf_debug_gold", false, GETB(general.ootfDebugGold), SETB(general.ootfDebugGold),
         "1 = allow Increase Gold in the Order of the Flame debug menu (env DRAKAN_OOTF_DEBUG_GOLD)"},
        {"general", "save_menu", false, [](const Settings& s) { return std::string(toIni(s.general.saveMenu)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "native")
                 s.general.saveMenu = SaveMenu::Native;
             else if (u == "modern")
                 s.general.saveMenu = SaveMenu::Modern;
         },
         "native = the game's own Save Game / Load Game screens, modern = the PC slot browser with large previews"},
        {"general", "title_menu", false, [](const Settings& s) { return std::string(toIni(s.general.titleMenu)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "native")
                 s.general.titleMenu = TitleMenu::Native;
             else if (u == "modern")
                 s.general.titleMenu = TitleMenu::Modern;
         },
         "native = the game's own title menu, modern = the PC main menu over the title art"},

        {"video", "fullscreen", false,
         [](const Settings& s) { return b2s(s.video.windowMode != WindowMode::Windowed); },
         [](Settings& s, const std::string& v) {
             bool b;
             if (s2b(v, b))
                 s.video.windowMode = b ? WindowMode::Borderless : WindowMode::Windowed;
         },
         nullptr},
        {"video", "window_mode", false, [](const Settings& s) { return std::string(toIni(s.video.windowMode)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "windowed")
                 s.video.windowMode = WindowMode::Windowed;
             else if (u == "borderless")
                 s.video.windowMode = WindowMode::Borderless;
             else if (u == "exclusive")
                 s.video.windowMode = WindowMode::Exclusive;
         },
         "windowed | borderless | exclusive (overrides 'fullscreen'; the settings menu writes both)"},
        {"video", "window_width", false, GETI(video.windowWidth), SETI(video.windowWidth), nullptr},
        {"video", "window_height", false, GETI(video.windowHeight), SETI(video.windowHeight), nullptr},
        {"video", "scale", false,
         [](const Settings& s) { return s.video.scaleAuto ? std::string("auto") : std::to_string(s.video.scale); },
         [](Settings& s, const std::string& v) {
             int n;
             if (lower(trim(v)) == "auto")
                 s.video.scaleAuto = true;
             else if (s2i(v, n) && n >= 1 && n <= 8) {
                 s.video.scaleAuto = false;
                 s.video.scale = n;
             }
         },
         nullptr},
        {"video", "aspect", false, [](const Settings& s) { return std::string(toIni(s.video.aspect)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "4:3")
                 s.video.aspect = Aspect::Ratio4x3;
             else if (u == "16:9")
                 s.video.aspect = Aspect::Ratio16x9;
             else if (u == "native")
                 s.video.aspect = Aspect::Native;
             else if (u == "stretch")
                 s.video.aspect = Aspect::Stretch;
             else if (u == "21:9")
                 s.video.aspect = Aspect::Ratio21x9;
             else if (u == "auto")
                 s.video.aspect = Aspect::Auto;
         },
         "4:3 (original) | 16:9 | 21:9 (widescreen: the 3D view gets a wider field of view) | auto (= window shape) | "
         "native | stretch"},
        {"video", "fov", false, GETF(video.fieldOfView, "%.0f"),
         [](Settings& s, const std::string& v) {
             float x;
             if (s2f(v, x) && std::isfinite(x))
                 s.video.fieldOfView = std::clamp(x, 60.0f, 120.0f);
         },
         "field of view in horizontal degrees at 4:3, 60 .. 120 (80 original); widescreen extends horizontally; live"},
        {"video", "vsync", false, GETB(video.vsync), SETB(video.vsync), nullptr},
        {"video", "filter", false, [](const Settings& s) { return std::string(toIni(s.video.filter)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "game")
                 s.video.filter = TexFilter::Game;
             else if (u == "point")
                 s.video.filter = TexFilter::Point;
             else if (u == "bilinear")
                 s.video.filter = TexFilter::Bilinear;
         },
         nullptr},
        {"video", "deinterlace", false, [](const Settings& s) { return std::string(toIni(s.video.deinterlace)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "weave")
                 s.video.deinterlace = Deinterlace::Weave;
             else if (u == "bob")
                 s.video.deinterlace = Deinterlace::Bob;
             else if (u == "blend")
                 s.video.deinterlace = Deinterlace::Blend;
         },
         nullptr},
        {"video", "flicker_filter", false, GETB(video.flickerFilter), SETB(video.flickerFilter), nullptr},
        {"video", "sharp_present", false, GETB(video.sharpPresent), SETB(video.sharpPresent), nullptr},
        {"video", "brightness", false, GETF(video.brightness, "%.2f"),
         [](Settings& s, const std::string& v) {
             float x;
             if (s2f(v, x) && std::isfinite(x))
                 s.video.brightness = std::clamp(x, 0.5f, 1.5f);
         },
         "brightness multiplier for the game picture, 0.5 .. 1.5 (1 = original); live"},
        {"video", "contrast", false, GETF(video.contrast, "%.2f"),
         [](Settings& s, const std::string& v) {
             float x;
             if (s2f(v, x) && std::isfinite(x))
                 s.video.contrast = std::clamp(x, 0.5f, 1.5f);
         },
         "contrast around mid-gray for the game picture, 0.5 .. 1.5 (1 = original); live"},
        {"video", "renderer", false, [](const Settings& s) { return s.video.renderer; },
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "webgpu" || u == "vulkan" || u == "d3d11" || u == "sw")
                 s.video.renderer = u;
         },
         nullptr},
        {"video", "world_rate", false,
         [](const Settings& s) {
             return s.video.worldRate == 0 ? std::string("uncapped")
                                           : std::to_string(s.video.worldRate == 60 ? 60 : 30);
         },
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "30")
                 s.video.worldRate = 30;
             else if (u == "60")
                 s.video.worldRate = 60;
             else if (u == "uncapped")
                 s.video.worldRate = 0;
             else
                 s.video.worldRate = 30;
         },
         "world updates: uncapped (default, no fixed upper limit), 60 (up to 60 FPS), or 30 (original cadence); "
         "restart required"},
        {"video", "frame_limit", false,
         [](const Settings& s) {
             return s.video.frameLimit == kFrameLimitAuto ? std::string("auto") : std::to_string(s.video.frameLimit);
         },
         [](Settings& s, const std::string& v) {
             int n;
             const std::string u = lower(trim(v));
             if (u.empty() || u == "auto")
                 s.video.frameLimit = kFrameLimitAuto;
             else if (s2i(u, n))
                 s.video.frameLimit = std::max(0, n);
         },
         "presentation frame rate cap: auto = the display refresh while vsync is off (no cap with vsync on), 0 = off, "
         "or frames per second; does not raise the world update rate"},
        {"video", "anisotropic", false, GETI(video.anisotropic), SETI(video.anisotropic),
         "anisotropic filtering: 1 (off), 2, 4, 8, 16"},
        {"video", "hardware_texture_filter", false, GETB(video.hardwareTextureFilter),
         SETB(video.hardwareTextureFilter),
         "1 = the bilinear taps of texture filtering are done by the texture unit (the same picture, faster); 0 = by "
         "the shader as before"},
        {"video", "texture_upscale", false,
         [](const Settings& s) {
             return s.video.textureUpscale == 0 ? std::string("auto") : std::to_string(s.video.textureUpscale);
         },
         [](Settings& s, const std::string& v) {
             int n;
             if (lower(trim(v)) == "auto")
                 s.video.textureUpscale = 0;
             else if (s2i(v, n) && n >= 1)
                 s.video.textureUpscale = n;
         },
         "texture upscaling factor: auto, 1 (off), 2, 4"},
        {"video", "texture_upscale_filter", false, GETS(video.textureUpscaleFilter),
         [](Settings& s, const std::string& v) { s.video.textureUpscaleFilter = trim(v); },
         "algorithm used for texture upscaling (names depend on the build)"},
        {"video", "mip_bias", false,
         [](const Settings& s) { return s.video.mipBiasAuto ? std::string("auto") : fmt("%.2f", s.video.mipBias); },
         [](Settings& s, const std::string& v) {
             float n;
             if (lower(trim(v)) == "auto")
                 s.video.mipBiasAuto = true;
             else if (s2f(v, n) && std::isfinite(n)) {
                 s.video.mipBias = n;
                 s.video.mipBiasAuto = false;
             }
         },
         "texture LOD bias: auto follows internal resolution, negative = sharper, positive = softer"},
        {"video", "hd_textures", false, GETB(video.hdTextures), SETB(video.hdTextures),
         "1 = use replacement textures from the overrides folder"},
        {"video", "terrain_distance", false, GETF(video.terrainDistance, "%.2f"), SETF(video.terrainDistance),
         "the ground keeps its textures this many times further out, 1 (original) .. 4; about twice the terrain "
         "drawing work at 2"},
        {"video", "view_distance", false, GETF(video.viewDistance, "%.2f"), SETF(video.viewDistance),
         "the world is drawn and its distance fog ends this many times further out, 1 (original) .. 3; creatures, "
         "sounds and events keep their original distances"},
        {"video", "far_scenery", false, GETB(video.farScenery), SETB(video.farScenery),
         "1 = with view_distance above 1 the world also draws the hills, islands and sea the level only shows "
         "from nearer places, so it does not end in a straight edge; in the Order of the Flame levels it also "
         "draws the hills and banks in sight that their lists leave out at view_distance 1; 0 = only what the level "
         "lists for each place"},
        {"video", "terrain_detail", false, GETB(video.terrainDetail), SETB(video.terrainDetail),
         "1 = fine detail and large-scale variation on the ground and mountains, 0 = the terrain as before"},
        {"video", "terrain_detail_strength", false, GETF(video.terrainDetailStrength, "%.2f"),
         SETF(video.terrainDetailStrength), "strength of the terrain detail, 0.25 .. 2 (1 = default)"},
        {"video", "terrain_cliffs", false, GETB(video.terrainCliffs), SETB(video.terrainCliffs),
         "1 = steep terrain faces take their texture from the side (no stretching; moves patches there), 0 = as "
         "before"},
        {"video", "material_detail", false, GETS(video.materialDetail),
         [](Settings& s, const std::string& v) {
             const std::string u = lower(v);
             if (u == "off" || u == "0")
                 s.video.materialDetail = "off";
             else if (u == "hard" || u == "1" || u == "on")
                 s.video.materialDetail = "hard";
             else if (u == "all" || u == "2")
                 s.video.materialDetail = "all";
         },
         "relief shading from the HD pack's material maps: off (the picture as before) | hard (terrain, stone, wood, "
         "metal) | all (also characters and foliage)"},
        {"video", "material_detail_strength", false, GETF(video.materialDetailStrength, "%.2f"),
         SETF(video.materialDetailStrength), "strength of the relief shading, 0.25 .. 2 (1 = default)"},
        {"video", "material_specular", false, GETF(video.materialSpecular, "%.2f"), SETF(video.materialSpecular),
         "highlight from the level's light on smooth materials, 0 .. 1 (0 = none)"},
        {"video", "texture_dump", false, GETB(video.textureDump), SETB(video.textureDump),
         "1 = write decoded textures to disk (for making replacements)"},
        {"video", "hud_scale", false,
         [](const Settings& s) {
             return s.video.hudScale <= 0.0f ? std::string("auto") : fmt("%.2f", s.video.hudScale);
         },
         [](Settings& s, const std::string& v) {
             float x;
             if (lower(trim(v)) == "auto")
                 s.video.hudScale = 0.0f;
             else if (s2f(v, x))
                 s.video.hudScale = std::min(1.5f, std::max(0.5f, x));
         },
         "size of the HUD, in-game text and subtitle bar: auto (follows the output size) or 0.5 .. 1.5 (1.0 = the "
         "original 4:3 proportion)"},
        {"video", "hud_aspect_correct", false, GETB(video.hudAspectCorrect), SETB(video.hudAspectCorrect),
         "1 = HUD and menu panels keep their 4:3 proportions in widescreen (full-screen fades stay full width)"},
        {"video", "smooth_menu_highlight", false, GETB(video.smoothMenuHighlight), SETB(video.smoothMenuHighlight),
         "1 = soften the checkerboard fire effect of the highlighted menu entry the way a CRT showed it"},
        {"video", "show_fps", false, GETI(video.showFps),
         [](Settings& s, const std::string& v) {
             int n;
             if (s2i(v, n))
                 s.video.showFps = n < 0 ? 0 : n > 2 ? 2 : n;
         },
         "FPS counter: 0 = off, 1 = simple (game fps, presented fps, frame time), 2 = detailed (+ 1% low, CPU load, "
         "GPU). F2 cycles it in game"},
        {"video", "fps_position", false, GETS(video.fpsPosition),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "top-left" || u == "top-right" || u == "bottom-left" || u == "bottom-right")
                 s.video.fpsPosition = u;
         },
         "corner of the FPS counter: top-left | top-right | bottom-left | bottom-right"},
        {"video", "vertex_processing", false, GETS(video.vertexProcessing),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "cpu" || u == "gpu" || u == "auto")
                 s.video.vertexProcessing = u;
         },
         "where the 3D shapes of the game are worked out: cpu = on the processor, as the game always did | gpu = on "
         "the graphics card | auto = the graphics card where it is proven to give the same picture, the processor "
         "elsewhere. Both give the same picture; applies while the game runs"},
        {"video", "upscaler", false, GETS(video.upscaler),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "auto" || u == "dlss" || u == "fsr")
                 s.video.upscaler = u;
         },
         "who upscales the 3D world when dlss is not off (renderer = d3d11): auto = NVIDIA DLSS on an RTX card, AMD FSR "
         "on every other one | dlss | fsr. FSR runs on any Direct3D 12 GPU and needs AMD's amd_fidelityfx_*.dll next to "
         "the exe; the driver picks the FSR version"},
        {"video", "dlss", false, GETS(video.dlss),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "off" || u == "dlaa" || u == "quality" || u == "balanced" || u == "performance")
                 s.video.dlss = u;
             else if (u == "on")
                 s.video.dlss = "quality";
         },
         "upscaling of the 3D world with NVIDIA DLSS or AMD FSR (see upscaler; the HUD stays native): off | dlaa "
         "(full resolution, anti-aliasing only) | quality | balanced | performance. DLSS needs an RTX GPU and "
         "nvngx_dlss.dll next to the exe; both need renderer = d3d11; on the other renderers any value but off runs a "
         "temporal anti-aliasing pass at full resolution instead (no upscaling)"},
        {"video", "dlss_preset", false, GETS(video.dlssPreset),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "auto" || u == "j" || u == "k" || u == "l" || u == "m")
                 s.video.dlssPreset = u;
         },
         "DLSS model preset: auto (SDK default for the mode) | j | k | l | m (SR hints; runtime support varies; not "
         "DLSS 5)"},
        {"video", "dlss_sharpness", false, GETF(video.dlssSharpness, "%.2f"), SETF(video.dlssSharpness),
         "optional extra sharpening of the upscaled image, 0 .. 1"},
        {"video", "frame_generation", false, GETS(video.frameGeneration),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "off" || u == "2x" || u == "3x" || u == "4x")
                 s.video.frameGeneration = u;
             else if (u == "on")
                 s.video.frameGeneration = "2x";
         },
         "frame generation: off | 2x | 3x | 4x images shown for each frame of the game. Movement looks smoother; the "
         "game does not run faster and does not react sooner. Pauses while the game alone makes as many frames per "
         "second as the screen can show. Needs renderer = d3d11. 3x and 4x run as 2x"},
        {"video", "frame_generator", false, GETS(video.frameGenerator),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "auto" || u == "dlss" || u == "fsr")
                 s.video.frameGenerator = u;
         },
         "what makes the extra images: auto (AMD FSR, or DLSS in a build without AMD's files) | fsr (any recent card) | "
         "dlss (GeForce RTX 40 or 50, needs vsync)"},
        {"video", "reflex", false, GETS(video.reflex),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "off" || u == "on" || u == "boost")
                 s.video.reflex = u;
         },
         "NVIDIA Reflex while DLSS makes the extra images: off | on | boost (also keeps the card's clock high). DLSS "
         "frame generation cannot run without it, so off acts as on"},
        {"video", "ambient_occlusion", false, GETS(video.ambientOcclusion),
         [](Settings& s, const std::string& v) {
             const std::string mode = lower(trim(v));
             s.video.ambientOcclusion = mode == "ssao" || mode == "hbao" ? mode : "off";
         },
         "screen-space ambient occlusion: off | ssao | hbao"},
        {"video", "modern_water", false, GETB(video.modernWater), SETB(video.modernWater),
         "water shading on native water layers; requires DXR 1.1"},
        {"video", "ray_reflections", false, GETB(video.rayReflections), SETB(video.rayReflections),
         "ray-traced water and rough opaque-material reflections, including resident offscreen geometry; default off"},
        {"video", "ray_gi", false, GETB(video.rayGlobalIllumination), SETB(video.rayGlobalIllumination),
         "ray-traced diffuse indirect lighting from nearby scene surfaces; experimental, default off"},
        {"video", "ray_shadows", false, GETB(video.rayShadows), SETB(video.rayShadows),
         "hardware ray-traced soft shadows from native lights and ambient occlusion, including alpha-tested foliage"},
        {"video", "poly_near_clip", false, GETB(video.polyNearClip), SETB(video.polyNearClip),
         "1 = clip effect polygons (ribbons, beams) at the camera instead of drawing them whole; fixes streaks and "
         "flashes when the camera is inside an effect"},
        {"video", "foliage_wind", false, GETS(video.foliageWind),
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "off" || u == "0" || u == "false" || u == "no")
                 s.video.foliageWind = "off";
             else if (u == "grass")
                 s.video.foliageWind = "grass";
             else if (u == "all" || u == "1" || u == "on" || u == "true" || u == "yes" || u == "leaves")
                 s.video.foliageWind = "all";
             else if (u == "classic")
                 s.video.foliageWind = "classic";
         },
         "experimental wind in the vegetation, render only: off | grass (grass, flowers and ferns bend in the wind and "
         "away from the player) | all (also the leaves of trees, trunks stay still) | classic (whole trees lean, the "
         "first version)"},
        {"video", "foliage_wind_strength", false, GETF(video.foliageWindStrength, "%.2f"),
         SETF(video.foliageWindStrength), "how far foliage leans and how hard gusts blow, 0.25 .. 2 (1 = default)"},
        {"video", "lod_distance", false, GETF(video.lodDistance, "%.2f"), SETF(video.lodDistance),
         "characters and creatures keep their detailed model this many times further out, 1 (original PS2 distances) "
         ".. 8; above 1 a simplified model that changes a character's look is never used"},
        {"video", "draw_distance", false, GETF(video.drawDistance, "%.2f"), SETF(video.drawDistance),
         "people, creatures, plants and props are drawn this many times further out, 1 (original) .. 4; pickups "
         "use at least 4; the level's view distance limits both"},
        {"video", "draw_distance_taper", false, GETB(video.drawDistanceTaper), SETB(video.drawDistanceTaper),
         "1 = draw_distance extends scenery to at most 70000 units and large props keep their own distance, "
         "0 = full draw_distance factor; pickups always bypass this cap"},
        {"video", "dlss_neural", false, GETB(video.dlssNeural), SETB(video.dlssNeural),
         "DLSS 5 neural rendering: 0 off, 1 on; independent of Super Resolution; always costs frame rate; requires a "
         "supported NVIDIA GPU and NVIDIA's signed nvngx_dlssnr.dll in the nr folder"},
        {"video", "dlss_neural_resolution", false, GETS(video.dlssNeuralResolution),
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "output" || u == "render" || u == "half")
                 s.video.dlssNeuralResolution = u;
         },
         "the picture DLSS 5 neural rendering works on: output (the finished 3D picture) | render (with a reduced DLSS "
         "SR mode, the reduced picture before SR) | half (half the width and height; only its change is added; fastest)"},
        {"video", "dlss_neural_strength", false, GETF(video.dlssNeuralStrength, "%.2f"),
         SETF(video.dlssNeuralStrength),
         "how much of the DLSS 5 picture is shown over the game's own, 0.1 .. 1; costs the same at any value"},
        {"video", "dlss_neural_keep_colors", false, GETB(video.dlssNeuralKeepColors), SETB(video.dlssNeuralKeepColors),
         "1 = DLSS 5 changes only light and contrast and the colours stay the game's, 0 = its own colours too"},
        {"video", "dlss_neural_style", false, GETS(video.dlssNeuralStyle),
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "natural" || u == "standard" || u == "cinematic")
                 s.video.dlssNeuralStyle = u;
         },
         "how DLSS 5 treats light and contrast: natural (changes the most) | standard | cinematic (the least)"},
        {"subtitles", "narration", false, GETB(subtitles.narration), SETB(subtitles.narration),
         "1 = show subtitles for the intro / outro narration (text files in the subtitles folder)"},
        {"subtitles", "size", false,
         [](const Settings& s) {
             return s.subtitles.size <= 0.0f ? std::string("auto") : fmt("%.2f", s.subtitles.size);
         },
         [](Settings& s, const std::string& v) {
             float x;
             if (lower(trim(v)) == "auto")
                 s.subtitles.size = 0.0f;
             else if (s2f(v, x))
                 s.subtitles.size = x;
         },
         "size of the narration subtitles: auto (by window height) or 0.5 .. 3.0"},
        {"subtitles", "dialogue_scale", false, GETF(subtitles.dialogueScale, "%.2f"),
         [](Settings& s, const std::string& v) {
             float x;
             if (s2f(v, x))
                 s.subtitles.dialogueScale = std::clamp(x, 0.75f, 1.4f);
         },
         "size of in-game dialogue subtitles: 0.75 .. 1.40"},

        {"audio", "enabled", false, GETB(audio.enabled), SETB(audio.enabled), nullptr},
        {"audio", "volume", false, GETI(audio.volume), SETI(audio.volume), nullptr},
        {"audio", "voice_volume", false, GETI(audio.voiceVolume), SETI(audio.voiceVolume), nullptr},
        {"audio", "effects_volume", false, GETI(audio.effectsVolume), SETI(audio.effectsVolume), nullptr},
        {"audio", "device", false, GETS(audio.device),
         [](Settings& s, const std::string& v) { s.audio.device = trim(v); }, nullptr},

        // ---------------- drakan_input.ini ----------------
        {"general", "capture_mouse", true, GETB(controls.captureMouse), SETB(controls.captureMouse), nullptr},
        {"general", "release_on_esc", true, GETB(controls.releaseOnEsc), SETB(controls.releaseOnEsc), nullptr},
        {"general", "toggle_key", true, GETS(controls.toggleKey),
         [](Settings& s, const std::string& v) { s.controls.toggleKey = upperCopy(trim(v)); }, nullptr},
        {"general", "look_mode", true, [](const Settings& s) { return std::string(toIni(s.controls.lookMode)); },
         [](Settings& s, const std::string& v) {
             std::string u = lower(trim(v));
             if (u == "direct")
                 s.controls.lookMode = LookMode::Direct;
             else if (u == "stick")
                 s.controls.lookMode = LookMode::Stick;
         },
         nullptr},
        {"mouse", "sensitivity_x", true, GETF(controls.sensX, "%.4f"), SETF(controls.sensX), nullptr},
        {"mouse", "sensitivity_y", true, GETF(controls.sensY, "%.4f"), SETF(controls.sensY), nullptr},
        {"mouse", "invert_x", true, GETB(controls.invertX), SETB(controls.invertX), nullptr},
        {"mouse", "invert_y", true, GETB(controls.invertY), SETB(controls.invertY), nullptr},
        {"menu", "inventory_mouse", true, GETB(controls.inventoryMouse), SETB(controls.inventoryMouse), nullptr},
        {"mouse", "pitch_persist", true, GETB(controls.pitchPersist), SETB(controls.pitchPersist), nullptr},
        {"mouse", "camera_follow", true, GETF(controls.cameraFollow, "%.0f"), SETF(controls.cameraFollow),
         "how quickly the camera catches up as Rynn moves; turning stays locked (0 = the game's own rubber band)"},
        {"mouse", "bow_aim", true,
         [](const Settings& s) {
             return std::string(s.controls.bowAimModern ? "modern" : s.controls.bowAimNative ? "native" : "ootf");
         },
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "modern" || u == "classic" || u == "ootf" || u == "native" || u == "ps2") {
                 s.controls.bowAimModern = u == "modern";
                 s.controls.bowAimNative = u == "native" || u == "ps2";
             }
         },
         "ootf: left click fires (auto-aim), right click toggles the sight; native: the original PS2 bow; modern: hold "
         "left to aim, release to shoot"},
        {"mouse", "free_combat", true, GETB(controls.freeCombat), SETB(controls.freeCombat),
         "mouse turns Rynn through attack animations while no target is locked"},
        {"mouse", "dragon_mode", true, GETS(controls.dragonMode),
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "mouse" || u == "direct")
                 s.controls.dragonMode = "mouse";
             else if (u == "stick")
                 s.controls.dragonMode = "stick";
         },
         "Arokh: mouse = the mouse turns and pitches him directly like on foot; stick = the mouse drives the game's "
         "right stick (the PS2 flight feel)"},
        {"mouse", "dragon_sensitivity", true, GETF(controls.dragonScale, "%.2f"), SETF(controls.dragonScale),
         "dragon_mode = mouse: multiplies sensitivity_x / sensitivity_y while you steer Arokh"},
        {"mouse", "dragon_smoothing", true, GETF(controls.dragonSmoothing, "%.0f"), SETF(controls.dragonSmoothing),
         "dragon_mode = mouse: ease the mouse steering over this many ms (0 = raw)"},
        {"mouse", "dragon_camera_carry", true, GETB(controls.dragonCameraCarry), SETB(controls.dragonCameraCarry),
         "dragon_mode = mouse: the view behind Arokh turns with each mouse turn at once (0 = the game's flight camera "
         "swings round about half a second later)"},
        {"keyboard", "strafe", true, GETB(controls.strafeKeys), SETB(controls.strafeKeys), nullptr},
        {"keyboard", "dragon_strafe", true, GETB(controls.dragonStrafe), SETB(controls.dragonStrafe),
         "with strafe = 1, A / D strafe Arokh too, flying or on the ground, either dragon_mode (0 = A / D turn him)"},
        {"keyboard", "walk_scale", true, GETF(controls.walkScale, "%.2f"), SETF(controls.walkScale), nullptr},
        {"keyboard", "toggle_run", true, GETB(controls.toggleRun), SETB(controls.toggleRun), nullptr},
        {"keyboard", "curve_compensation", true, GETB(controls.curveCompensation), SETB(controls.curveCompensation),
         nullptr},
        {"keyboard", "directional_attack", true, GETS(controls.directionalAttack),
         [](Settings& s, const std::string& v) {
             const std::string u = lower(trim(v));
             if (u == "modifier" || u == "tap" || u == "always" || u == "off")
                 s.controls.directionalAttack = u;
         },
         "when W / A / S / D + attack is a directional special move: modifier = only while DIRECTIONAL_ATTACK (Left "
         "Alt) is held, tap = movement key pressed with the attack, always = whenever a movement key is held, off = "
         "arrow keys only"},
        {"gamepad", "enabled", true, GETB(controls.gamepadEnabled), SETB(controls.gamepadEnabled), nullptr},
        {"gamepad", "deadzone", true, GETF(controls.gamepadDeadzone, "%.2f"), SETF(controls.gamepadDeadzone), nullptr},
        {"gamepad", "layout", true, GETS(controls.gamepadLayout), SETS(controls.gamepadLayout), nullptr},
        {"gamepad", "debug_menu_combo", true, GETS(controls.debugMenuCombo), SETS(controls.debugMenuCombo), nullptr},
        {"gamepad", "directional_attack", true, GETS(controls.padDirectionalAttack),
         SETS(controls.padDirectionalAttack), nullptr},
        {"gamepad", "directional_modifier", true, GETS(controls.padDirectionalModifier),
         SETS(controls.padDirectionalModifier), nullptr},
        {"gamepad", "stick_click_crouch", true, GETB(controls.padStickCrouch), SETB(controls.padStickCrouch), nullptr},
        {"gamepad", "quick_bar_stick", true, GETB(controls.padQuickBarStick), SETB(controls.padQuickBarStick), nullptr},
        {"gamepad", "icon_bottom", true, GETS(controls.padIcons[0]), SETS(controls.padIcons[0]), nullptr},
        {"gamepad", "icon_right", true, GETS(controls.padIcons[1]), SETS(controls.padIcons[1]), nullptr},
        {"gamepad", "icon_left", true, GETS(controls.padIcons[2]), SETS(controls.padIcons[2]), nullptr},
        {"gamepad", "icon_top", true, GETS(controls.padIcons[3]), SETS(controls.padIcons[3]), nullptr},
        {"gamepad", "icon_l1", true, GETS(controls.padIcons[4]), SETS(controls.padIcons[4]), nullptr},
        {"gamepad", "icon_r1", true, GETS(controls.padIcons[5]), SETS(controls.padIcons[5]), nullptr},
        {"gamepad", "icon_l2", true, GETS(controls.padIcons[6]), SETS(controls.padIcons[6]), nullptr},
        {"gamepad", "icon_r2", true, GETS(controls.padIcons[7]), SETS(controls.padIcons[7]), nullptr},
        {"gamepad", "icon_select", true, GETS(controls.padIcons[8]), SETS(controls.padIcons[8]), nullptr},
        {"gamepad", "icon_start", true, GETS(controls.padIcons[9]), SETS(controls.padIcons[9]), nullptr},
    };
    return f;
}

std::string joinActions(const std::vector<std::string>& a) {
    std::string s;
    for (size_t i = 0; i < a.size(); ++i) {
        if (i)
            s += " | ";
        s += a[i];
    }
    return s;
}

// Canonical action token: upper case, but ACT:/CMD: ids keep a lower case "0x" prefix and hex digits ("ACT:0x0e") like
// the shipped ini.
std::string normToken(const std::string& in) {
    std::string t = upperCopy(trim(in));
    if (t.rfind("ACT:", 0) == 0 || t.rfind("CMD:", 0) == 0) {
        for (size_t i = 4; i < t.size(); ++i)
            t[i] = drakan::common::asciiLower(t[i]);
    }
    return t;
}

BindingLayer parseLayer(const IniDoc& doc, const std::string& section) {
    BindingLayer l;
    for (const auto& e : doc.entries(section)) {
        BindingLine b;
        b.source = upperCopy(e.key);
        b.docLine = e.line;
        std::stringstream ss(e.value);
        std::string a;
        while (std::getline(ss, a, '|')) {
            a = normToken(a);
            if (a.empty() || a == "NONE")
                continue;
            // The old slot actions ACT:0x02..0x06 are quick slots 1..5 (input/Config.cpp Config::migrate).
            if (section == "bindings" && a.size() == 8 && a.rfind("ACT:0x0", 0) == 0 && a[7] >= '2' && a[7] <= '6')
                a = std::string("QUICK") + char(a[7] - 1);
            if (std::find(b.actions.begin(), b.actions.end(), a) == b.actions.end())
                b.actions.push_back(a);
        }
        if (!b.actions.empty())
            l.lines.push_back(std::move(b));
    }
    if (section == "bindings") {
        // Match the input module's implicit shortcuts so an older ini shows its effective F5/F8 bindings.
        for (const auto& [key, action] : {std::pair{"F5", "QUICKSAVE"}, std::pair{"F8", "QUICKLOAD"},
                                          std::pair{"F3", "DEBUG_MENU"}, std::pair{"LALT", "DIRECTIONAL_ATTACK"}})
            if (!doc.has(section, key) && l.sourcesFor(action).empty())
                l.bind(action, key);
    }
    return l;
}

void writeLayer(const BindingLayer& before, const BindingLayer& requested, IniDoc& doc, const std::string& section) {
    BindingLayer after = requested;
    if (section == "bindings")
        for (const auto& [key, action] : {std::pair{"F5", "QUICKSAVE"}, std::pair{"F8", "QUICKLOAD"},
                                          std::pair{"F3", "DEBUG_MENU"}, std::pair{"LALT", "DIRECTIONAL_ATTACK"}})
            if (!before.sourcesFor(action).empty() && requested.sourcesFor(action).empty() &&
                requested.actionsFor(key).empty())
                after.bind("NONE", key);
    if (section == "bindings")
        for (const auto& line : before.lines)
            if (after.actionsFor(line.source).empty() &&
                (std::find(line.actions.begin(), line.actions.end(), "QUICKSAVE") != line.actions.end() ||
                 std::find(line.actions.begin(), line.actions.end(), "QUICKLOAD") != line.actions.end() ||
                 std::find(line.actions.begin(), line.actions.end(), "DEBUG_MENU") != line.actions.end() ||
                 std::find(line.actions.begin(), line.actions.end(), "DIRECTIONAL_ATTACK") != line.actions.end()))
                after.bind("NONE", line.source); // preserve a deliberate unbind across input-config migration
    if (before == after)
        return;
    if (!doc.hasSection(section)) {
        std::vector<std::pair<std::string, std::string>> kv;
        for (const auto& l : after.lines)
            kv.emplace_back(l.source, joinActions(l.actions));
        doc.replaceEntries(section, kv);
        return;
    }
    // existing lines: delete the ones that vanished, rewrite the changed ones
    for (const auto& ol : before.lines) {
        if (ol.docLine < 0)
            continue;
        const BindingLine* cur = nullptr;
        for (const auto& nl : after.lines)
            if (nl.docLine == ol.docLine) {
                cur = &nl;
                break;
            }
        if (!cur)
            doc.deleteLine(ol.docLine);
        else if (cur->actions != ol.actions)
            doc.setLineValue(ol.docLine, joinActions(cur->actions));
    }
    for (const auto& nl : after.lines)
        if (nl.docLine < 0)
            doc.appendEntry(section, nl.source, joinActions(nl.actions));
}

// Stores one ini value into a setting. drakan_input.ini values first pass the schema the game's own reader uses
// (input/IniSchema.h): a value the game would reject leaves the setting unchanged, an accepted one reaches the setter
// in its written spelling ("TWIN_STICK" -> "twin_stick", "direct" -> "mouse", "r3+l3" -> "L3+R3").
void applyField(const Field& f, Settings& s, const std::string& raw) {
    if (!f.input) {
        f.set(s, raw);
        return;
    }
    const inputini::KeySpec* spec = inputini::findKey(f.section, f.key);
    const std::string text = trim(raw);
    inputini::Value value;
    if (!spec || !inputini::parseValue(*spec, text, value))
        return;
    const std::string canonical = inputini::canonicalText(*spec, value);
    f.set(s, canonical.empty() ? text : canonical);
}

} // namespace

// ---- BindingLayer text defaults / pure functions
// ---------------------------------------------------------------------------
Settings parseSettings(const IniDoc& drakan, const IniDoc& input, const IniDoc& defaultInput) {
    Settings s;
    for (const Field& f : fields()) {
        const IniDoc& d = f.input ? input : drakan;
        if (d.has(f.section, f.key))
            applyField(f, s, d.get(f.section, f.key));
        else if (f.input && defaultInput.has(f.section, f.key))
            applyField(f, s, defaultInput.get(f.section, f.key));
    }
    // A bindings section replaces the built-in set as soon as it appears (same rule as input/Config.cpp).
    s.controls.game =
        input.hasSection("bindings") ? parseLayer(input, "bindings") : parseLayer(defaultInput, "bindings");
    s.controls.menu = input.hasSection("menu_bindings") ? parseLayer(input, "menu_bindings")
                                                        : parseLayer(defaultInput, "menu_bindings");
    if (!input.hasSection("bindings"))
        for (auto& l : s.controls.game.lines)
            l.docLine = -1;
    if (!input.hasSection("menu_bindings"))
        for (auto& l : s.controls.menu.lines)
            l.docLine = -1;
    return s;
}

void writeSettings(const Settings& before, const Settings& after, IniDoc& drakan, IniDoc& input) {
    for (const Field& f : fields()) {
        const std::string a = f.get(before), b = f.get(after);
        IniDoc& d = f.input ? input : drakan;
        if (a == b)
            continue;
        d.set(f.section, f.key, b, f.comment ? f.comment : "");
    }
    // The window mode is stored in two keys; keep them consistent even when only the mode changed.
    if (before.video.windowMode != after.video.windowMode) {
        drakan.set("video", "fullscreen", b2s(after.video.windowMode != WindowMode::Windowed));
        drakan.set("video", "window_mode", toIni(after.video.windowMode));
    }
    writeLayer(before.controls.game, after.controls.game, input, "bindings");
    writeLayer(before.controls.menu, after.controls.menu, input, "menu_bindings");
}

std::vector<std::string> changedKeys(const Settings& a, const Settings& b) {
    std::vector<std::string> out;
    for (const Field& f : fields())
        if (f.get(a) != f.get(b))
            out.push_back(std::string(f.input ? "input." : "") + f.section + "." + f.key);
    if (!(a.controls.game == b.controls.game))
        out.push_back("input.bindings");
    if (!(a.controls.menu == b.controls.menu))
        out.push_back("input.menu_bindings");
    return out;
}

namespace {
const Field* findField(const std::string& key) {
    for (const Field& f : fields())
        if (key == std::string(f.input ? "input." : "") + f.section + "." + f.key)
            return &f;
    return nullptr;
}
} // namespace

bool setSettingValue(Settings& s, const std::string& key, const std::string& value) {
    const Field* f = findField(key);
    if (!f)
        return false;
    applyField(*f, s, value);
    return true;
}

std::string settingValue(const Settings& s, const std::string& key) {
    const Field* f = findField(key);
    return f ? f->get(s) : std::string();
}

std::vector<std::string> settingKeys() {
    std::vector<std::string> v;
    for (const Field& f : fields())
        v.push_back(std::string(f.input ? "input." : "") + f.section + "." + f.key);
    return v;
}

std::string settingLabel(const std::string& key) {
    if (key == "video.fov")
        return "Field of view";
    if (key == "input.mouse.free_combat")
        return "Free mouse combat";
    if (key == "input.mouse.camera_follow")
        return "Camera follow";
    if (key == "input.mouse.dragon_mode")
        return "Arokh steering";
    if (key == "input.mouse.dragon_sensitivity")
        return "Arokh mouse sensitivity";
    if (key == "input.mouse.dragon_smoothing")
        return "Arokh mouse smoothing";
    if (key == "input.mouse.dragon_camera_carry")
        return "Arokh camera follows the mouse";
    if (key == "input.keyboard.dragon_strafe")
        return "A / D strafe on Arokh";
    if (key == "input.mouse.bow_aim")
        return "Bow combat";
    if (key == "input.gamepad.layout")
        return "On-foot stick layout";
    if (key == "input.gamepad.debug_menu_combo")
        return "Debug menu shortcut";
    if (key == "input.gamepad.directional_attack")
        return "Stick directional attacks";
    if (key == "input.gamepad.directional_modifier")
        return "Directional attack modifier";
    if (key == "input.gamepad.stick_click_crouch")
        return "L3 crouches";
    if (key == "input.gamepad.quick_bar_stick")
        return "Right stick browses quick items";
    if (key == "input.keyboard.directional_attack")
        return "Directional attacks";
    static const struct {
        const char* k;
        const char* v;
    } t[] = {
        {"video.fullscreen", "Window mode"},
        {"video.window_mode", "Window mode"},
        {"video.window_width", "Window size"},
        {"video.window_height", "Window size"},
        {"video.renderer", "Renderer"},
        {"video.scale", "Internal render scale"},
        {"video.aspect", "Aspect ratio"},
        {"video.vsync", "VSync"},
        {"video.filter", "Texture filtering"},
        {"video.deinterlace", "Deinterlacing"},
        {"video.flicker_filter", "Flicker filter"},
        {"video.sharp_present", "Sharp scaling"},
        {"video.brightness", "Brightness"},
        {"video.contrast", "Contrast"},
        {"video.world_rate", "World frame rate"},
        {"video.frame_limit", "Frame rate limit"},
        {"video.show_fps", "FPS counter"},
        {"video.fps_position", "FPS counter position"},
        {"video.anisotropic", "Anisotropic filtering"},
        {"video.hardware_texture_filter", "Hardware texture filtering"},
        {"video.texture_upscale", "Texture upscaling"},
        {"video.texture_upscale_filter", "Texture upscale filter"},
        {"video.mip_bias", "Mip bias"},
        {"video.hd_textures", "HD texture replacement"},
        {"video.terrain_distance", "Ground texture distance"},
        {"video.view_distance", "View distance"},
        {"video.far_scenery", "Far scenery"},
        {"video.terrain_detail", "Terrain detail"},
        {"video.terrain_detail_strength", "Terrain detail strength"},
        {"video.terrain_cliffs", "Cliff textures"},
        {"video.material_detail", "Material detail"},
        {"video.material_detail_strength", "Material detail strength"},
        {"video.material_specular", "Material highlights"},
        {"video.texture_dump", "Texture dump"},
        {"video.modern_water", "Modern water"},
        {"video.ray_reflections", "Ray-traced reflections"},
        {"video.ray_gi", "Ray-traced global illumination"},
        {"video.ray_shadows", "Ray-traced shadows"},
        {"video.poly_near_clip", "Clip effects at the camera"},
        {"video.foliage_wind", "Living foliage"},
        {"video.foliage_wind_strength", "Foliage wind strength"},
        {"video.lod_distance", "Character detail distance"},
        {"video.vertex_processing", "Vertex processing"},
        {"video.draw_distance", "Object draw distance"},
        {"video.draw_distance_taper", "Keep large objects at their distance"},
        {"video.upscaler", "Upscaler"},
        {"video.dlss", "Upscaling"},
        {"video.dlss_preset", "DLSS model"},
        {"video.dlss_sharpness", "Upscaling sharpness"},
        {"video.frame_generation", "Frame generation"},
        {"video.frame_generator", "Frame generator"},
        {"video.reflex", "NVIDIA Reflex"},
        {"video.hud_aspect_correct", "HUD aspect correction"},
        {"video.hud_scale", "HUD size"},
        {"video.smooth_menu_highlight", "Smooth menu highlight"},
        {"subtitles.narration", "Narration subtitles"},
        {"subtitles.size", "Subtitle size"},
        {"subtitles.dialogue_scale", "Dialogue subtitle size"},
        {"audio.enabled", "Sound"},
        {"audio.volume", "Master volume"},
        {"audio.voice_volume", "Voice volume"},
        {"audio.effects_volume", "Effects volume"},
        {"audio.device", "Output device"},
        {"general.skip_memcard_warning", "Skip memory card warning"},
        {"general.skip_intro_videos", "Skip intro videos"},
        {"general.ui_prompts", "Button prompts"},
        {"input.gamepad.icon_bottom", "Bottom button"},
        {"input.gamepad.icon_right", "Right button"},
        {"input.gamepad.icon_left", "Left button"},
        {"input.gamepad.icon_top", "Top button"},
        {"input.gamepad.icon_l1", "Left shoulder"},
        {"input.gamepad.icon_r1", "Right shoulder"},
        {"input.gamepad.icon_l2", "Left trigger"},
        {"input.gamepad.icon_r2", "Right trigger"},
        {"input.gamepad.icon_select", "Left menu button"},
        {"input.gamepad.icon_start", "Right menu button"},
        {"general.language", "Language"},
        {"general.cpu_affinity", "CPU cores"},
        {"general.settings_ui_scale", "Settings menu size"},
        {"general.modern_text_scale", "Modern UI text size"},
        {"general.inventory_screen", "Inventory screen"},
        {"general.pause_menu", "Pause menu"},
        {"general.show_issue_reporting", "Show Report an Issue"},
        {"general.dual_wield", "Dual wielding"},
        {"general.debug_menu", "Developer debug menu"},
        {"general.ootf_debug_gold", "Allow Increase Gold in Order of the Flame"},
        {"general.save_menu", "Save / load screens"},
        {"general.title_menu", "Title menu"},
    };
    for (const auto& e : t)
        if (key == e.k)
            return e.v;
    if (key == "input.bindings")
        return "Key bindings";
    if (key == "input.menu_bindings")
        return "Menu key bindings";
    if (key.rfind("input.", 0) == 0)
        return "Controls";
    return key;
}

// ---- FileIO / store
// ----------------------------------------------------------------------------------------------------------
FileIO FileIO::native() {
    FileIO io;
    io.read = [](const std::string& path, std::string& out) {
        std::ifstream f(path, std::ios::binary);
        if (!f)
            return false;
        std::stringstream ss;
        ss << f.rdbuf();
        out = ss.str();
        return true;
    };
    io.write = [](const std::string& path, const std::string& data) {
        const std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f)
                return false;
            f.write(data.data(), static_cast<std::streamsize>(data.size()));
            if (!f)
                return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        if (ec) { // some filesystems refuse to replace: fall back to copy
            std::filesystem::copy_file(tmp, path, std::filesystem::copy_options::overwrite_existing, ec);
            std::filesystem::remove(tmp, ec);
            return !ec;
        }
        return true;
    };
    return io;
}

SettingsStore::SettingsStore(Paths paths, FileIO io, std::string defaultInputIni)
    : paths_(std::move(paths)), io_(std::move(io)), defaultInput_(std::move(defaultInputIni)) {
    if (defaultInput_.empty())
        defaultInput_ = builtinDefaultInputIni();
    defaults_ = parseSettings(IniDoc(";"), IniDoc(";#"), IniDoc::parse(defaultInput_, ";#"));
    // drakan.ini defaults are the member initialisers of Settings (they match drakan_config.cpp kEntries).
    for (auto& l : defaults_.controls.game.lines)
        l.docLine = -1;
    for (auto& l : defaults_.controls.menu.lines)
        l.docLine = -1;
    loaded_ = defaults_;
}

void SettingsStore::loadFromText(const std::string& drakanText, const std::string& inputText, bool inputExisted) {
    drakan_ = IniDoc::parse(drakanText, ";");
    input_ = IniDoc::parse((inputExisted || !inputText.empty()) ? inputText : defaultInput_, ";#");
    rebuild();
}

void SettingsStore::rebuild() {
    loaded_ = parseSettings(drakan_, input_, IniDoc::parse(defaultInput_, ";#"));
}

bool SettingsStore::load(std::string* warnings) {
    std::string a, b;
    bool okA = io_.read(paths_.drakanIni, a);
    bool okB = io_.read(paths_.inputIni, b);
    if (!okA && warnings)
        *warnings += paths_.drakanIni + " not found, using defaults\n";
    if (!okB && warnings)
        *warnings += paths_.inputIni + " not found, using defaults\n";
    loadFromText(a, b, okB);
    setActivePromptStyle(loaded_.general.prompts);
    return true;
}

void SettingsStore::render(const Settings& s, std::string& drakanText, std::string& inputText) const {
    IniDoc d = drakan_, i = input_;
    writeSettings(loaded_, s, d, i);
    drakanText = d.serialize();
    inputText = i.serialize();
}

bool SettingsStore::save(const Settings& s, std::string* error) {
    std::string a, b;
    render(s, a, b);
    std::string curA = drakan_.serialize(), curB = input_.serialize();
    bool ok = true;
    if (a != curA) {
        if (!io_.write(paths_.drakanIni, a)) {
            ok = false;
            if (error)
                *error += "cannot write " + paths_.drakanIni + "\n";
        }
    }
    if (b != curB) {
        if (!io_.write(paths_.inputIni, b)) {
            ok = false;
            if (error)
                *error += "cannot write " + paths_.inputIni + "\n";
        }
    }
    if (ok)
        loadFromText(a, b, true);
    return ok;
}

} // namespace dsettings
