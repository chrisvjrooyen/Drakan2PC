#include "settings/Schema.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "gameui/MenuText.h"
#include "settings/Bindings.h"
#include "settings/ModsPage.h"
#include "settings/Store.h"

namespace dsettings {

using gameui::SettingChoice;
using gameui::SettingKind;
using gameui::SettingRow;
using gameui::SettingScope;
using gameui::SettingSection;

namespace {

std::string fmtc(const char* f, int a) {
    char b[96];
    std::snprintf(b, sizeof b, f, a);
    return b;
}
std::string fmtc(const char* f, int a, int b2) {
    char b[96];
    std::snprintf(b, sizeof b, f, a, b2);
    return b;
}
std::string fmtc(const char* f, int a, int b2, int c) {
    char b[96];
    std::snprintf(b, sizeof b, f, a, b2, c);
    return b;
}
std::string num(float v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6g", static_cast<double>(v));
    return b;
}

// Row builders. `s` gives the current value of field rows (currentValue in the ini spelling).
struct Builder {
    const Settings& s;
    SettingSection* sec = nullptr;

    SettingRow& row(const std::string& key, SettingKind kind, const char* label, std::string help, bool restart,
                    bool enabled) {
        SettingRow r;
        r.key = key;
        r.kind = kind;
        r.label = label;
        r.help = std::move(help);
        r.restart = restart;
        r.enabled = enabled;
        r.currentValue = settingValue(s, key);
        sec->rows.push_back(std::move(r));
        return sec->rows.back();
    }
    SettingRow& toggle(const std::string& key, const char* label, std::string help, bool restart = false,
                       bool enabled = true) {
        SettingRow& r = row(key, SettingKind::Toggle, label, std::move(help), restart, enabled);
        r.on = r.currentValue == r.onValue;
        return r;
    }
    // A choice over fixed values; the current one is the one whose value equals the field's ini spelling.
    SettingRow& choice(const std::string& key, const char* label, std::string help,
                       std::initializer_list<std::pair<const char*, const char*>> items, bool restart = false,
                       bool enabled = true) {
        SettingRow& r = row(key, SettingKind::Choice, label, std::move(help), restart, enabled);
        for (const auto& [v, l] : items)
            r.choices.push_back({v, l, true});
        select(r);
        return r;
    }
    static void select(SettingRow& r) {
        r.current = -1;
        for (size_t i = 0; i < r.choices.size(); ++i)
            if (r.choices[i].value == r.currentValue)
                r.current = static_cast<int>(i);
    }
    SettingRow& slider(const std::string& key, const char* label, std::string help, float value, float mn, float mx,
                       std::string format, float step, bool enabled = true) {
        SettingRow& r = row(key, SettingKind::Slider, label, std::move(help), false, enabled);
        r.value = value;
        r.min = mn;
        r.max = mx;
        r.format = std::move(format);
        r.step = step;
        r.currentValue = num(value);
        return r;
    }
    // Percent presets of a float field (0 = "Auto"): the current one by value, "Custom" when none matches.
    SettingRow& scaleChoice(const std::string& key, const char* label, std::string help, float value,
                            std::initializer_list<std::pair<float, const char*>> items, bool enabled = true) {
        SettingRow& r = row(key, SettingKind::Choice, label, std::move(help), false, enabled);
        r.currentLabel = "Custom";
        for (const auto& [v, l] : items) {
            char b[16];
            std::snprintf(b, sizeof b, "%.2f", static_cast<double>(v));
            r.choices.push_back({v <= 0.0f ? std::string("auto") : std::string(b), l, true});
            if (std::fabs(v - value) < 0.01f) {
                r.current = static_cast<int>(r.choices.size() - 1);
                r.currentLabel = l;
            }
        }
        return r;
    }
};

struct Res {
    int w, h;
};
const Res kResPresets[] = {{800, 600},  {1024, 768}, {1280, 960},  {1440, 1080}, {1600, 1200},
                           {1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3840, 2160}};

void displayPage(gameui::SettingPage& pg, const Settings& st, const SchemaEnv& env) {
    const VideoSettings& v = st.video;
    const HostCaps& caps = env.caps;
    const MonitorInfo& mon = env.monitor;
    pg.id = "display";
    pg.title = "Display";
    pg.description = caps.touchControls ? "Aspect ratio, frame rate, presentation and textures."
                                        : "Window and resolution, frame rate, presentation, textures, ray tracing and "
                                          "upscaling.";
    Builder b{st};

    pg.sections.push_back({caps.touchControls ? "Screen" : "Window and output", {}});
    b.sec = &pg.sections.back();
    if (!caps.touchControls) {
        SettingRow& r = b.choice(
            "video.window_mode", "Window mode",
            "Windowed, borderless fullscreen (recommended) or exclusive fullscreen. Alt+Enter and "
            "F11 also toggle fullscreen in game.",
            {{"windowed", "Windowed"}, {"borderless", "Borderless fullscreen"}, {"exclusive", "Exclusive fullscreen"}});
        r.choices[2].enabled = caps.exclusiveFullscreen;
        r.confirm = true;
    }
    if (caps.rendererChoice)
        b.choice("video.renderer", "Renderer",
                 "WebGPU is the shared renderer with portable temporal AA and compute ray tracing; it picks Vulkan "
                 "when the graphics driver has it and Direct3D 12 otherwise. Vulkan is the same renderer held to "
                 "Vulkan (it falls back to the automatic choice when Vulkan cannot start). Direct3D 11 adds NVIDIA "
                 "DLSS, DLSS ray reconstruction and hardware (DXR) ray tracing. Takes effect after a restart.",
                 {{"webgpu", "WebGPU (default)"}, {"vulkan", "Vulkan"}, {"d3d11", "Direct3D 11"}}, true);
    if (!caps.touchControls) {
        const bool windowed = v.windowMode == WindowMode::Windowed;
        SettingRow& r = b.row(kKeyWindowSize, SettingKind::Choice, windowed ? "Window size" : "Output resolution",
                              windowed ? "Size of the game window in pixels. Applied immediately; you can also drag "
                                         "the window edges."
                                       : "Borderless fullscreen always uses the desktop resolution of the monitor.",
                              false, true);
        r.currentValue = fmtc("%dx%d", v.windowWidth, v.windowHeight);
        r.currentLabel =
            windowed ? fmtc("%d x %d", v.windowWidth, v.windowHeight)
                     : fmtc(gameui::settingsText("Monitor native: %d x %d").c_str(), mon.nativeWidth, mon.nativeHeight);
        if (windowed) {
            for (const Res& rs : kResPresets) {
                if (rs.w > mon.nativeWidth || rs.h > mon.nativeHeight)
                    continue;
                const bool is43 = rs.w * 3 == rs.h * 4;
                char lb[64];
                std::snprintf(lb, sizeof lb, "%d x %d%s%s", rs.w, rs.h,
                              is43 ? "  (4:3)" : (rs.w * 9 == rs.h * 16 ? "  (16:9)" : ""),
                              (rs.w == mon.nativeWidth && rs.h == mon.nativeHeight) ? "  monitor native" : "");
                r.choices.push_back({fmtc("%dx%d", rs.w, rs.h), lb, true});
            }
        } else if (v.windowMode == WindowMode::Exclusive && !mon.modes.empty()) {
            for (const DisplayMode& m : mon.modes)
                r.choices.push_back(
                    {fmtc("%dx%d", m.width, m.height),
                     fmtc(gameui::settingsText("%d x %d @ %d Hz").c_str(), m.width, m.height, m.refreshHz), true});
        } else {
            r.emptyText = "Uses the desktop resolution";
        }
        Builder::select(r);
        r.confirm = true;
    }
    if (!caps.touchControls && v.windowMode == WindowMode::Windowed) {
        SettingRow& r = b.row(kKeyWindowCustom, SettingKind::Size, "Custom window size",
                              "Any size between 640x480 and the monitor size.", false, true);
        r.scope = SettingScope::OverlayOnly;
        r.width = v.windowWidth;
        r.height = v.windowHeight;
        r.minWidth = 640;
        r.minHeight = 480;
        r.maxWidth = std::max(640, mon.nativeWidth);
        r.maxHeight = std::max(480, mon.nativeHeight);
        r.currentValue = fmtc("%dx%d", v.windowWidth, v.windowHeight);
        r.confirm = true;
    }
    b.choice("video.aspect", "Aspect ratio",
             "4:3 is the original picture. 16:9, 21:9 and Auto (the shape of the window) widen the 3D view; menus, "
             "movies and loading screens stay 4:3. Native and Stretch only change how the picture is fitted.",
             {{"4:3", "4:3 (original)"},
              {"16:9", "16:9 widescreen"},
              {"21:9", "21:9 ultrawide"},
              {"auto", "Auto (window shape)"},
              {"native", "Native (as set by the game)"},
              {"stretch", "Stretch to window"}});
    b.scaleChoice("video.hud_scale", "HUD size",
                  "Size of the health / mana orbs, in-game text and subtitle bar. Auto keeps them reasonable on large "
                  "and wide outputs; 100% is the original 4:3 size. They shrink towards the nearest screen edge or "
                  "corner.",
                  v.hudScale,
                  {{0.0f, "Auto"},
                   {0.5f, "50%"},
                   {0.6f, "60%"},
                   {0.7f, "70%"},
                   {0.8f, "80%"},
                   {0.9f, "90%"},
                   {1.0f, "100% (original)"},
                   {1.25f, "125%"},
                   {1.5f, "150%"}});
    b.slider("video.fov", "Field of view",
             "How much of the world you can see. Horizontal degrees at 4:3; widescreen adds more at the sides. 80 is "
             "original. Changes the gameplay view without resizing the HUD or menus.",
             v.fieldOfView, 60.0f, 120.0f, "%.0f degrees", 1.0f);
    b.toggle("video.hud_aspect_correct", "HUD aspect correction",
             "In widescreen keep the HUD and in-game panels at their 4:3 proportions (round orbs stay round). Off "
             "stretches them with the picture.");
    {
        SettingRow& r =
            b.row("video.scale", SettingKind::Choice, "Internal render scale",
                  "Auto follows the visible picture height, up to 8x, and uses 1x on Direct3D 11 shared-memory GPUs. "
                  "Choose a fixed scale to set the resolution yourself. Higher scales sharpen rendering and cost "
                  "performance.",
                  true, caps.internalResolution);
        r.choices.push_back({"auto", "Auto", true});
        for (int s = 1; s <= 8; ++s)
            r.choices.push_back(
                {std::to_string(s), fmtc(gameui::settingsText("%dx  (about %d lines)").c_str(), s, s * 448), true});
        const int idx = v.scaleAuto ? 0 : v.scale;
        r.currentLabel = idx == 0 ? std::string("Auto")
                                  : fmtc(gameui::settingsText("%dx  (%d lines)").c_str(), idx, idx * 512 / 2 * 2);
        Builder::select(r);
        r.confirm = true;
    }

    pg.sections.push_back({"Picture", {}});
    b.sec = &pg.sections.back();
    b.slider("video.brightness", "Brightness",
             "Brightens or darkens the game picture (1.00 = original). Raise it if caves and night scenes look black "
             "on your screen. Menus and this overlay keep their own brightness.",
             v.brightness, 0.5f, 1.5f, "%.2f", 0.05f, caps.pictureTone)
        .needs = "Needs the WebGPU, Vulkan or Direct3D 11 renderer.";
    b.slider("video.contrast", "Contrast",
             "Spreads the picture's tones apart around mid-gray (1.00 = original). Lower values lift dark areas and "
             "soften bright ones.",
             v.contrast, 0.5f, 1.5f, "%.2f", 0.05f, caps.pictureTone)
        .needs = "Needs the WebGPU, Vulkan or Direct3D 11 renderer.";

    pg.sections.push_back({"Presentation", {}});
    b.sec = &pg.sections.back();
    b.choice("video.world_rate", "World frame rate",
             "Uncapped is the default and uses the optimized CPU path with no fixed upper limit. Original restores the "
             "game's 30 FPS world cadence; 60 allows up to 60 FPS. CPU improvements remain enabled in every mode. "
             "Takes effect after a restart.",
             {{"uncapped", "Uncapped (default)"}, {"60", "Capped (up to 60 FPS)"}, {"30", "Original (30 FPS)"}}, true);
    b.toggle("video.vsync", "VSync",
             "Shows each frame in step with the monitor refresh: even motion, no tearing and less processor time "
             "(recommended). Off shows frames as soon as they are ready, slightly sooner, but the picture can tear.");
    {
        const std::string display = mon.refreshHz > 0
                                        ? fmtc(gameui::settingsText("Match the display (%d Hz)").c_str(), mon.refreshHz)
                                        : gameui::settingsText("Match the display");
        SettingRow& r = b.row("video.frame_limit", SettingKind::Choice, "Frame rate limit",
                              "The most frames shown per second. Match the display (recommended) shows at most one "
                              "frame per monitor refresh while VSync is off, for even motion and much less processor "
                              "time; with VSync on, VSync already does this. Off lets the game draw as fast as it can, "
                              "which keeps the processor busy and shows uneven, torn frames on most monitors. This "
                              "does not change the speed of the game.",
                              false, caps.frameLimiter);
        r.choices.push_back({"auto", display, true});
        for (int f : {0, 30, 50, 60, 72, 90, 100, 120, 144, 165, 240})
            r.choices.push_back({std::to_string(f),
                                 f == 0 ? std::string("Off") : fmtc(gameui::settingsText("%d fps").c_str(), f), true});
        r.currentLabel = v.frameLimit == kFrameLimitAuto ? display
                         : v.frameLimit == 0             ? std::string("Off")
                                                         : fmtc("%d fps", v.frameLimit);
        Builder::select(r);
    }
    {
        SettingRow& r = b.choice("video.show_fps", "FPS counter",
                                 "Shows the game's frame rate and the presented frame rate / frame time in a corner. "
                                 "Detailed adds 1% low, CPU load and the GPU. F2 cycles it during play.",
                                 {{"0", "Off"}, {"1", "Simple"}, {"2", "Detailed"}});
        r.current = std::clamp(v.showFps, 0, 2);
    }
    {
        SettingRow& r = b.choice("video.fps_position", "FPS counter position",
                                 "Which corner of the window the FPS counter is drawn in.",
                                 {{"top-left", "Top left"},
                                  {"top-right", "Top right"},
                                  {"bottom-left", "Bottom left"},
                                  {"bottom-right", "Bottom right"}});
        if (r.current < 0)
            r.current = 0;
    }
    b.choice("video.deinterlace", "Deinterlacing",
             "Weave shows the finished frame as stored (sharp). Bob shows one field per refresh. Blend averages lines.",
             {{"weave", "Weave (sharp)"}, {"bob", "Bob"}, {"blend", "Blend"}});
    b.toggle("video.smooth_menu_highlight", "Smooth menu highlight",
             "The highlighted menu entry is a fire effect that is a noisy checkerboard on a PC screen. On softens it "
             "the way a TV did.");
    b.toggle("video.poly_near_clip", "Clip effects at the camera (fixes streaks and flashes)",
             caps.polyNearClip ? "Spell beams, ribbons and trails that pass through the camera are cut cleanly instead "
                                 "of flashing across the screen as streaks."
                               : "Needs the PAL executable layout; not available for this disc.",
             caps.polyNearClip || v.polyNearClip);
    b.toggle("video.flicker_filter", "Flicker filter",
             "Keep the game's own anti-flicker blend. It softens the picture, so it is off by default.");
    b.toggle("video.sharp_present", "Sharp scaling",
             "Area-average downscale and sharp-bilinear upscale in the final blit. Off = plain bilinear.");

    pg.sections.push_back({"Textures", {}});
    b.sec = &pg.sections.back();
    b.choice("video.filter", "Texture filtering",
             "Game: as each draw asks. Point: force nearest (crisp, pixel look). Bilinear: force smooth.",
             {{"game", "Game default"}, {"point", "Point (nearest)"}, {"bilinear", "Bilinear"}});
    {
        SettingRow& r =
            b.row("video.anisotropic", SettingKind::Choice, "Anisotropic filtering",
                  "Keeps textures sharp at grazing angles (floors, walls in the distance).", false, caps.anisotropic);
        for (int o : {1, 2, 4, 8, 16})
            r.choices.push_back({std::to_string(o), o == 1 ? std::string("Off") : fmtc("%dx", o), true});
        r.currentLabel = v.anisotropic <= 1 ? std::string("Off") : fmtc("%dx", v.anisotropic);
        Builder::select(r);
    }
    b.toggle("video.hardware_texture_filter", "Hardware texture filtering",
             "The graphics card's texture units do the smoothing of textures: the same picture, faster at high "
             "render scales. Off does it in the shader as before.");
    {
        SettingRow& r = b.row("video.texture_upscale", SettingKind::Choice, "Texture upscaling",
                              "Enlarges the original low resolution textures with a filter when they are loaded.", true,
                              caps.textureUpscale);
        for (int o : {0, 1, 2, 4})
            r.choices.push_back({o == 0 ? std::string("auto") : std::to_string(o),
                                 o == 0   ? std::string("Auto")
                                 : o == 1 ? std::string("Off")
                                          : fmtc("%dx", o),
                                 true});
        r.currentLabel = v.textureUpscale == 0   ? std::string("Auto")
                         : v.textureUpscale == 1 ? std::string("Off")
                                                 : fmtc("%dx", v.textureUpscale);
        Builder::select(r);
    }
    {
        SettingRow& r =
            b.row("video.texture_upscale_filter", SettingKind::Choice, "Upscale filter",
                  "Algorithm used for texture upscaling.", true, caps.textureUpscale && v.textureUpscale != 1);
        r.needs = "Needs texture upscaling (not Off).";
        for (const auto& f : caps.textureUpscaleFilters)
            r.choices.push_back({f, f, true});
        r.currentLabel = v.textureUpscaleFilter;
        r.emptyText = "none available";
        Builder::select(r);
    }
    {
        SettingRow& r = b.row("video.mip_bias", SettingKind::Choice, "Mip bias",
                              "Auto compensates for internal resolution. Manual values shift texture detail: negative "
                              "= sharper (can shimmer), positive = softer. Does not change model polygons.",
                              false, caps.mipBias);
        r.choices.push_back({"auto", "Auto", true});
        for (int i = -8; i <= 8; ++i) {
            char value[32];
            std::snprintf(value, sizeof value, "%.2f", i * 0.25);
            r.choices.push_back({value, value, true});
        }
        // Keep an existing hand-edited value selectable without rounding it to one of the menu presets.
        if (!v.mipBiasAuto &&
            std::none_of(r.choices.begin(), r.choices.end(), [&](const auto& c) { return c.value == r.currentValue; }))
            r.choices.push_back({r.currentValue, r.currentValue, true});
        r.currentLabel = v.mipBiasAuto ? "Auto" : r.currentValue;
        Builder::select(r);
    }
    b.toggle("video.hd_textures", "HD texture replacement",
             "Load replacement textures from the overrides folder instead of the disc textures.", true,
             caps.hdTextures);
    b.slider("video.terrain_distance", "Ground texture distance",
             caps.terrainDistance
                 ? "How far away hills and mountains keep their ground textures before the level's coarse far colour "
                   "map takes over: 1 = the original PlayStation 2 distance, 2 = twice as far. Costly: 2 is about "
                   "twice the terrain drawing work."
                 : "Needs the PAL executable layout; not available for this disc.",
             v.terrainDistance, 1.0f, 4.0f, "x%.2f", 0.25f, caps.terrainDistance);
    b.slider("video.view_distance", "View distance",
             caps.viewDistance
                 ? "How far the world is drawn before the distance haze hides it: 1 = the original PlayStation 2 "
                   "distance, 2 = twice as far, with the haze moved out with it. Far islands and mountains appear. "
                   "Creatures, sounds and events keep their original distances. Costly: more ground and objects "
                   "are drawn, several times the work in the large Order of the Flame levels."
                 : "Needs the PAL executable layout; not available for this disc.",
             v.viewDistance, 1.0f, 3.0f, "x%.2f", 0.25f, caps.viewDistance);
    b.toggle("video.far_scenery", "Far scenery",
             caps.viewDistance
                 ? "With a view distance above 1, also draws the hills, islands and sea that the level only shows "
                   "from nearer places, so the world does not end in a straight edge. In the Order of the Flame "
                   "levels it also draws, at the original distance, the hills and river banks in sight that the "
                   "level's own lists leave out. Off draws only what the level shows from where you are."
                 : "Needs the PAL executable layout; not available for this disc.",
             false, caps.viewDistance);
    b.toggle("video.terrain_detail", "Terrain detail",
             caps.terrainDetail
                 ? "Adds fine surface detail and large-scale variation to the ground and mountains, fixed in the "
                   "world. Off shows the terrain exactly as before."
                 : "Adds fine surface detail to the ground and mountains. Needs the Direct3D 11 renderer.",
             false, caps.terrainDetail);
    b.slider("video.terrain_detail_strength", "Terrain detail strength",
             "How strong the added terrain detail is (1 = default).", v.terrainDetailStrength, 0.25f, 2.0f, "%.2f",
             0.05f, caps.terrainDetail && v.terrainDetail)
        .needs = "Needs terrain detail.";
    b.toggle("video.terrain_cliffs", "Cliff textures",
             caps.terrainDetail
                 ? "Steep mountain faces take their ground texture from the side instead of from above, so it is no "
                   "longer stretched into streaks. Patches of grass and rock on such faces then sit elsewhere than "
                   "in the original picture. Off shows the terrain exactly as before."
                 : "Removes the stretched textures on steep mountain faces. Needs the Direct3D 11 renderer.",
             false, caps.terrainDetail);
    b.choice("video.material_detail", "Material detail",
             caps.materialDetail
                 ? "Shades the relief inside HD textures (stones, planks, rock) from the level's light, using the "
                   "material maps made with the HD textures. Hard surfaces: terrain, stone, wood, metal. All: also "
                   "characters and foliage. Off shows the picture exactly as before."
                 : "Shades the relief inside HD textures. Needs the Direct3D 11 renderer.",
             {{"off", "Off"}, {"hard", "Hard surfaces"}, {"all", "All"}}, false, caps.materialDetail && v.hdTextures)
        .needs = "Needs HD texture replacement and the material maps (made with the HD textures).";
    b.slider("video.material_detail_strength", "Material detail strength",
             "How strong the relief shading is (1 = default).", v.materialDetailStrength, 0.25f, 2.0f, "%.2f", 0.05f,
             caps.materialDetail && v.hdTextures && v.materialDetail != "off")
        .needs = "Needs material detail.";
    b.slider("video.material_specular", "Material highlights",
             "A highlight from the level's light on smooth materials (0 = none). The roughness of a material is "
             "an estimate, so this can look glossy; off by default.",
             v.materialSpecular, 0.0f, 1.0f, "%.2f", 0.05f,
             caps.materialDetail && v.hdTextures && v.materialDetail != "off")
        .needs = "Needs material detail.";
    b.toggle("video.texture_dump", "Texture dump",
             "Write every decoded texture to disk. For texture artists; costs performance.", false, caps.textureDump);
    b.choice("video.ambient_occlusion", "Ambient occlusion",
             "Darkens contact areas and corners using visible scene depth. HBAO samples the horizon in several "
             "directions and costs more than SSAO.",
             {{"off", "Off"}, {"ssao", "SSAO"}, {"hbao", "HBAO"}});

    pg.sections.push_back({"Ray tracing", {}});
    b.sec = &pg.sections.back();
    b.toggle("video.ray_shadows", "Ray-traced shadows",
             "Soft ray-traced shadows from native scene lights plus ray-traced ambient occlusion. Includes offscreen "
             "resident props and alpha-tested foliage.",
             false, caps.modernWater || v.rayShadows);
    b.toggle("video.modern_water", "Modern water (experimental)",
             caps.modernWaterStatus.empty() ? "Wave spectrum, refraction, depth absorption, shoreline foam, caustics "
                                              "and Fresnel shading on native water layers."
                                            : caps.modernWaterStatus,
             false, caps.modernWater || v.modernWater);
    b.toggle("video.ray_reflections", "Ray-traced reflections",
             "Water and rough opaque-material reflections include resident geometry outside the view. "
             "Object and alpha-tested material coverage remains partial.",
             false, caps.modernWater || v.rayReflections);
    b.toggle("video.ray_gi", "Ray-traced global illumination",
             "Experimental diffuse light bounced from nearby scene surfaces. Adds indirect illumination to "
             "opaque materials; scene and material coverage remains partial.",
             false, caps.modernWater || v.rayGlobalIllumination);

    pg.sections.push_back({"Models", {}});
    b.sec = &pg.sections.back();
    b.slider("video.lod_distance", "Character detail distance",
             caps.modelDetail ? "How far away characters and creatures keep their detailed model: 1 = the original "
                                "PlayStation 2 distances (a villager is simplified from 6000 units, Rynn from 2300), "
                                "4 = four times further. Above 1, a simplified model that changes a character's look "
                                "(other clothes, another hair colour) is never used."
                              : "Needs the PAL executable layout; not available for this disc.",
             v.lodDistance, 1.0f, 8.0f, "x%.1f", 0.5f, caps.modelDetail);
    b.slider("video.draw_distance", "Object draw distance",
             caps.modelDetail ? "How far away people, creatures, plants and props are drawn before they fade out. "
                                "Pickups always use four times their original draw distance. The level's view "
                                "distance limits both. Costly: 1.5 is about 40 percent more geometry in a meadow."
                              : "Needs the PAL executable layout; not available for this disc.",
             v.drawDistance, 1.0f, 4.0f, "x%.2f", 0.25f, caps.modelDetail);
    b.toggle("video.draw_distance_taper", "Keep large objects at their distance",
             caps.modelDetail
                 ? "With an object draw distance above 1, people, plants and small objects are still "
                   "drawn further out, but large buildings, rocks and trees that the game already draws "
                   "far away keep their original distance. They were most of the cost of the option. Above 2, "
                   "people stop at the same distance."
                 : "Needs the PAL executable layout; not available for this disc.",
             false, caps.modelDetail && v.drawDistance > 1.0f)
        .needs = "Needs an object draw distance above 1.";

    pg.sections.push_back({"Vegetation", {}});
    b.sec = &pg.sections.back();
    b.choice("video.foliage_wind", "Living foliage (experimental)",
             caps.foliageWind ? "A wind that rolls across the level in gusts. Grass: grass, flowers and ferns bend "
                                "with it and away from you (or Arokh) as you pass. Grass and leaves: the leaves of "
                                "trees flutter too while trunks and branches stay still. Whole trees: the first "
                                "version, whole trees lean. Only changes how they are drawn; nothing is saved."
                              : "Needs the PAL executable layout; not available for this disc.",
             {{"off", "Off"}, {"grass", "Grass"}, {"all", "Grass and leaves"}, {"classic", "Whole trees"}}, false,
             caps.foliageWind || v.foliageWind != "off");
    b.slider("video.foliage_wind_strength", "Wind strength",
             "How far foliage moves and how hard the gusts blow (1 = default).", v.foliageWindStrength, 0.25f, 2.0f,
             "%.2f", 0.05f, caps.foliageWind && v.foliageWind != "off")
        .needs = "Needs living foliage.";

    // The mode setting drives NVIDIA DLSS or AMD FSR only on a renderer that has them (caps.vendorUpscalers: Direct3D
    // 11). On the shared renderer (WebGPU on Vulkan / Direct3D 12 / OpenGL) the same setting switches a temporal
    // anti-aliasing pass on, at full internal resolution: the page says so instead of offering modes that would not be
    // DLSS or FSR.
    const bool portableAa = caps.dlss && !caps.vendorUpscalers;
    const bool fsr = !portableAa && caps.upscalerInUse == "fsr";
    pg.sections.push_back({portableAa ? "Anti-aliasing" : "Upscaling", {}});
    b.sec = &pg.sections.back();
    // Neural rendering rows only appear when the player has added NVIDIA's runtime (and on an NVIDIA GPU).
    if (caps.dlssNeural)
        b.toggle(
            "video.dlss_neural", "DLSS 5 neural rendering",
            "NVIDIA's neural model repaints light, skin and surface detail of the 3D scene before the HUD is "
            "drawn. It changes the look of the game and always lowers the frame rate. The first time in "
            "a session it is switched on, the game stands still for a second or two. Needs a supported NVIDIA GPU.",
            false, true);
    if (caps.dlssNeural && !caps.dlssNeuralStatus.empty()) {
        SettingRow& r =
            b.row("video.dlss_neural_status", SettingKind::Info, "Runtime status", caps.dlssNeuralStatus, false, true);
        r.text = caps.dlssNeuralStatus;
    }
    { // Only what this PC can run is offered, plus the stored choice.
        SettingRow& r = b.row("video.upscaler", SettingKind::Choice, "Upscaler",
                              "Auto uses NVIDIA DLSS on an RTX card and AMD FSR on every other one. FSR runs on any "
                              "graphics card with Direct3D 12.",
                              false, !portableAa && (caps.upscalerDlss || caps.upscalerFsr || v.upscaler != "auto"));
        r.choices.push_back({"auto", "Auto", true});
        if (caps.upscalerDlss || v.upscaler == "dlss")
            r.choices.push_back({"dlss", "NVIDIA DLSS", caps.upscalerDlss});
        if (caps.upscalerFsr || v.upscaler == "fsr")
            r.choices.push_back({"fsr", "AMD FSR", caps.upscalerFsr});
        r.currentLabel = v.upscaler == "dlss" ? "NVIDIA DLSS" : v.upscaler == "fsr" ? "AMD FSR" : "Auto";
        r.needs = portableAa ? "Needs the Direct3D 11 renderer." : "Needs an NVIDIA RTX card or AMD's FSR files.";
        Builder::select(r);
    }
    if (portableAa) {
        static const char* ids[] = {"dlaa", "quality", "balanced", "performance"};
        static const char* names[] = {"DLAA", "Quality", "Balanced", "Performance"};
        SettingRow& r = b.row(
            "video.dlss", SettingKind::Choice, "Temporal anti-aliasing",
            "This renderer has no NVIDIA DLSS. On runs a temporal anti-aliasing pass over the 3D world at full "
            "internal "
            "resolution: smoother edges, no upscaling and no gain in frame rate. NVIDIA DLSS Super Resolution needs "
            "the Direct3D 11 renderer (Renderer, above); the DLSS mode chosen there is kept.",
            false, true);
        r.choices.push_back({"off", "Off", true});
        bool kept = false;
        for (int i = 1; i < 4; ++i)
            if (v.dlss == ids[i]) { // a DLSS mode from the Direct3D 11 renderer: the same pass here, the value is kept
                r.choices.push_back(
                    {ids[i], gameui::settingsText(std::string("On (DLSS ") + names[i] + " on Direct3D 11)"), true});
                kept = true;
            }
        if (!kept)
            r.choices.push_back({"dlaa", "On", true});
        r.currentLabel = v.dlss == "off" ? "Off" : r.choices.back().label;
        Builder::select(r);
    } else {
        const bool nvidia = caps.upscalerInUse == "dlss";
        SettingRow& r =
            b.row("video.dlss", SettingKind::Choice,
                  nvidia ? "DLSS SR (experimental)" : (fsr ? "FSR (experimental)" : "Upscaling (experimental)"),
                  !caps.dlssStatus.empty() ? caps.dlssStatus
                  : fsr ? "AMD FSR upscaling for the 3D world only. Native AA = anti-aliasing at full resolution; "
                          "Quality / Balanced / Performance render the world at a lower resolution and reconstruct it."
                        : "NVIDIA DLSS Super Resolution for the 3D world only (needs an RTX GPU). World/HUD "
                          "separation is experimental. DLAA = anti-aliasing at full resolution; Quality / "
                          "Balanced / Performance render the world at a lower resolution and reconstruct it.",
                  false, caps.dlss || v.dlss != "off");
        static const char* ids[] = {"off", "dlaa", "quality", "balanced", "performance"};
        const char* const names[] = {"Off", fsr ? "Native AA" : "DLAA", "Quality", "Balanced", "Performance"};
        int cur = 0;
        for (int i = 0; i < 5; ++i)
            if (v.dlss == ids[i])
                cur = i;
        for (int i = 0; i < 5; ++i)
            if (i == 0 || caps.dlss)
                r.choices.push_back({ids[i], names[i], true});
        r.currentLabel = names[cur];
        Builder::select(r);
    }
    if (caps.dlssNeural)
        b.choice("video.dlss_neural_resolution", "Neural rendering resolution",
                 "The picture DLSS 5 works on. Output: the finished 3D picture (highest cost), recommended at "
                 "1080p. Half: at half size, and only its changes are added to the full picture (lowest cost), "
                 "recommended at 4K. Render: the smaller picture before DLSS SR enlarges it (same as Output without "
                 "a reduced SR mode).",
                 {{"output", "Output resolution"}, {"render", "Render resolution"}, {"half", "Half resolution"}}, false,
                 v.dlssNeural)
            .needs = "Needs DLSS 5 neural rendering.";
    if (caps.dlssNeural) {
        b.choice("video.dlss_neural_style", "Neural rendering style",
                 "How DLSS 5 treats light and contrast. Natural changes the most, Cinematic the least.",
                 {{"natural", "Natural"}, {"standard", "Standard"}, {"cinematic", "Cinematic"}}, false, v.dlssNeural)
            .needs = "Needs DLSS 5 neural rendering.";
        b.toggle("video.dlss_neural_keep_colors", "Keep the game's colours",
                 "DLSS 5 changes only light and contrast. Off: its own colours too (cloth and skin turn cooler).",
                 false, v.dlssNeural)
            .needs = "Needs DLSS 5 neural rendering.";
        b.slider("video.dlss_neural_strength", "Neural rendering strength",
                 "How much of the DLSS 5 picture is shown over the game's own. The cost is the same at any value.",
                 v.dlssNeuralStrength, 0.1f, 1.0f, "%.2f", 0.05f, v.dlssNeural)
            .needs = "Needs DLSS 5 neural rendering.";
    }
    {
        SettingRow& r =
            b.choice("video.dlss_preset", "DLSS model",
                     "Super Resolution preset hint, subject to SDK/runtime support. Auto uses the SDK "
                     "default. Presets do not select DLSS 5 neural rendering.",
                     {{"auto", "Auto"}, {"j", "Preset J"}, {"k", "Preset K"}, {"l", "Preset L"}, {"m", "Preset M"}},
                     false, caps.dlss && !portableAa && !fsr && v.dlss != "off");
        r.needs = portableAa ? "Needs NVIDIA DLSS (the Direct3D 11 renderer)."
                  : fsr      ? "Only for NVIDIA DLSS."
                             : "Needs DLSS SR (not Off).";
        if (r.current < 0)
            r.current = 0;
    }
    b.slider("video.dlss_sharpness", fsr ? "FSR sharpness" : "DLSS sharpness",
             fsr ? "Extra sharpening after upscaling, before the HUD (0 = none). Applies live."
                 : "Extra sharpening after Super Resolution and optional neural rendering, before the HUD (0 = none). "
                   "Applies live without resetting temporal history.",
             v.dlssSharpness, 0.0f, 1.0f, "%.2f", 0.05f, caps.dlss && !portableAa && v.dlss != "off")
        .needs = portableAa ? "Needs NVIDIA DLSS (the Direct3D 11 renderer)."
                 : fsr      ? "Needs FSR (not Off)."
                            : "Needs DLSS SR (not Off).";

    pg.sections.push_back({"Frame generation", {}});
    b.sec = &pg.sections.back();
    // A value that is not offered stays visible while it is the chosen one, so that the player can leave it.
    const bool dlssImages = caps.frameGenerationDlss || v.frameGenerator == "dlss";
    {
        SettingRow& r = b.row(
            "video.frame_generation", SettingKind::Choice, "Frame generation",
            dlssImages
                ? "The graphics card adds images between the frames of the game, so movement looks smoother. The game "
                  "itself does not run faster and does not react sooner. It only helps while your screen can show more "
                  "frames per second than the game makes, and pauses by itself otherwise. 3x and 4x need NVIDIA DLSS "
                  "on a GeForce RTX 50 card."
                : "AMD FSR adds an image between every two frames of the game, so movement looks smoother. The game "
                  "itself does not run faster and does not react sooner. It only helps while your screen can show more "
                  "frames per second than the game makes, and pauses by itself otherwise. Runs on any recent graphics "
                  "card.",
            false, caps.frameGeneration || v.frameGeneration != "off");
        for (const char* amount : {"off", "2x", "3x", "4x"}) {
            const std::string id = amount;
            if (dlssImages || id == "off" || id == "2x" || id == v.frameGeneration)
                r.choices.push_back({id, id == "off" ? "Off" : id, true});
        }
        r.needs = "Needs the Direct3D 11 renderer.";
        Builder::select(r);
    }
    const bool generating = caps.frameGeneration && v.frameGeneration != "off";
    if (generating && !caps.frameGenerationStatus.empty()) {
        SettingRow& r = b.row("video.frame_generation_status", SettingKind::Info, "Status", caps.frameGenerationStatus,
                              false, true);
        r.text = caps.frameGenerationStatus;
    }
    if (dlssImages) {
        b.choice("video.frame_generator", "Frame generator",
                 "What makes the extra images. NVIDIA DLSS needs a GeForce RTX 40 or 50 card and VSync. Automatic "
                 "takes DLSS where both are there and AMD FSR otherwise.",
                 {{"auto", "Automatic"}, {"dlss", "NVIDIA DLSS"}, {"fsr", "AMD FSR"}}, false, generating)
            .needs = "Needs frame generation.";
        b.choice("video.reflex", "NVIDIA Reflex",
                 "Keeps the delay between your input and the picture short while DLSS makes the extra images. DLSS "
                 "cannot make them without it, so Off acts as On. Boost also keeps the card's clock high.",
                 {{"off", "Off"}, {"on", "On"}, {"boost", "Boost"}}, false, generating && v.frameGenerator != "fsr")
            .needs = "Needs frame generation with NVIDIA DLSS.";
    }
}

void audioPage(gameui::SettingPage& pg, const Settings& st, const SchemaEnv& env) {
    const AudioSettings& a = st.audio;
    pg.id = "audio";
    pg.title = "Audio";
    pg.description = "Voice and effects levels, the whole mix and the output device.";
    Builder b{st};
    pg.sections.push_back({"Sound mix", {}});
    b.sec = &pg.sections.back();
    b.slider("audio.voice_volume", "Voice volume", "Spoken dialogue level.", static_cast<float>(a.voiceVolume), 0.0f,
             100.0f, "%d%%", 5.0f, a.enabled)
        .integer = true;
    b.slider("audio.effects_volume", "Effects volume", "Gameplay effects and ambient sounds.",
             static_cast<float>(a.effectsVolume), 0.0f, 100.0f, "%d%%", 5.0f, a.enabled)
        .integer = true;
    pg.sections.push_back({"Output", {}});
    b.sec = &pg.sections.back();
    b.toggle("audio.enabled", "Sound",
             "Off silences the output; the sound chip is still emulated so the game runs the same.");
    {
        SettingRow& r = b.slider("audio.volume", "Master volume",
                                 "Overall loudness in percent. Values above 100 amplify and can clip.",
                                 static_cast<float>(a.volume), 0.0f, 200.0f, "%d%%", 5.0f, a.enabled);
        r.integer = true;
        r.currentValue = std::to_string(a.volume);
        r.needs = "Needs Sound on.";
    }
    {
        SettingRow& r = b.row("audio.device", SettingKind::Choice, "Output device",
                              "Default follows the Windows default device, also when it changes.", true,
                              env.caps.audioDeviceSelect);
        r.choices.push_back({"default", "System default", true});
        for (const auto& d : env.audioDevices)
            r.choices.push_back({d, d, true});
        r.currentLabel = (a.device.empty() || a.device == "default") ? std::string("System default") : a.device;
        Builder::select(r);
        if (a.device.empty())
            r.current = 0;
    }
}

// "L2+R2" -> "L2 + R2", or "LT + RT" on an Xbox pad (a [gamepad] button combination as the player reads it).
std::string comboName(const std::string& combo) {
    std::string out;
    for (size_t at = 0; at <= combo.size();) {
        const size_t end = std::min(combo.find('+', at), combo.size());
        const std::string button = combo.substr(at, end - at), name = padButtonLabel(button);
        out += (at ? " + " : "") + (name.empty() ? button : name);
        at = end + 1;
    }
    return out;
}

// The modern pages' read-only controller layout (the native Controller screen's pad diagram, which the modern menus
// hide): what each button does in the game's current controller scheme on foot and on Arokh (padLayout), then the
// port's gamepad extras that are on. Modern only: the F1 overlay has its own controller view with the same data. The
// sections lead the Controls page (foldGameOptions puts the game's Control scheme above them).
void controllerLayout(gameui::SettingPage& pg, const ControlSettings& c, bool pad) {
    const int scheme = controllerScheme();
    const char letter = controllerSchemeLetter(scheme);
    const auto info = [](SettingSection& sec, std::string key, std::string label, std::string text, std::string help) {
        SettingRow r;
        r.key = std::move(key);
        r.kind = SettingKind::Info;
        r.scope = SettingScope::ModernOnly;
        r.label = std::move(label);
        r.text = std::move(text);
        r.help = std::move(help);
        r.focusable = true;
        sec.rows.push_back(std::move(r));
    };
    pg.sections.push_back({gameui::settingsText(std::string("Controller layout (scheme ") + letter + ")"), {}});
    SettingSection& lay = pg.sections.back();
    for (const PadLayoutLine& l : padLayout(scheme, c.gamepadLayout == "twin_stick")) {
        std::string text = gameui::settingsText(l.onFoot);
        std::string help = gameui::settingsText(l.button) + ": " + gameui::settingsText(l.onFoot);
        if (!l.onArokh.empty()) {
            text += "   (" + gameui::settingsText("Arokh") + ": " + gameui::settingsText(l.onArokh) + ")";
            help += " " + gameui::settingsText("on foot,") + " " + gameui::settingsText(l.onArokh) + " " +
                    gameui::settingsText("while riding Arokh");
        }
        help += ". " + gameui::settingsText("Controller scheme") + " " + letter + "; " +
                gameui::settingsText("change it with Control scheme on this page.");
        info(lay, "pad_layout." + l.id, l.button, std::move(text), std::move(help));
    }
    if (!pad)
        return;
    SettingSection extras{"Gamepad extras", {}};
    const char* attack = padButtonFor(0x4006, scheme, PadMode::OnFoot);
    const std::string attackName = attack ? padButtonLabel(attack) : "Attack";
    if (c.padStickCrouch)
        info(extras, "pad_extra.stick_crouch", padButtonLabel("L3"), "Crouch (on foot)",
             "Click the left stick to crouch, or to dodge on the move (L3 crouches, under Gamepad).");
    if (c.padDirectionalAttack != "off") {
        const bool modifier = c.padDirectionalAttack == "modifier";
        if (!modifier || (!c.padDirectionalModifier.empty() && c.padDirectionalModifier != "NONE")) {
            const std::string mod = comboName(c.padDirectionalModifier);
            const std::string attackRu = gameui::settingsText(attackName);
            const std::string help =
                modifier ? gameui::settingsText("Hold") + " " + mod + " " +
                               gameui::settingsText("(the directional attack modifier): Rynn stands and the left stick "
                                                    "works as the D-pad; press") +
                               " " + attackRu + " " +
                               gameui::settingsText("for a special move in the stick's direction, with a drawn melee "
                                                    "weapon.")
                         : gameui::settingsText("Push the left stick and press") + " " + attackRu + " " +
                               gameui::settingsText("for a special move in that direction, with a drawn melee weapon.");
            info(extras, "pad_extra.directional_attack",
                 (modifier ? gameui::settingsText("Hold") + " " + mod + " + " + gameui::settingsText("Left stick + ")
                           : gameui::settingsText("Left stick + ")) +
                     attackRu,
                 "Directional attack",
                 help + " " + gameui::settingsText("(Stick directional attacks, under Gamepad)."));
        }
    }
    if (c.padQuickBarStick)
        if (const char* quick = padButtonFor(0x403a, scheme, PadMode::OnFoot))
            info(extras, "pad_extra.quick_bar_stick",
                 gameui::settingsText("Hold") + " " + gameui::settingsText(padButtonLabel(quick)) + " + " +
                     gameui::settingsText("Right stick"),
                 "Browse quick items",
                 gameui::settingsText("While you hold Quick Inventory (") +
                     gameui::settingsText(padButtonLabel(quick)) +
                     gameui::settingsText("), push the right stick left or right to step through the quick items. "
                                          "Release to use the highlighted item (a weapon is drawn, or put away if "
                                          "already in hand; a consumable is used), then the bar closes (Right stick "
                                          "browses quick items, under Gamepad)."));
    if (!extras.rows.empty())
        pg.sections.push_back(std::move(extras));
}

// What is printed on the player's controller, for Button prompts = Custom.
void buttonLabels(gameui::SettingPage& pg, const Settings& st, bool pad) {
    pg.sections.push_back({"Controller button labels", {}});
    Builder b{st};
    b.sec = &pg.sections.back();
    const std::initializer_list<std::pair<const char*, const char*>> face = {{"auto", "As detected"},
                                                                             {"A", "A"},
                                                                             {"B", "B"},
                                                                             {"X", "X"},
                                                                             {"Y", "Y"},
                                                                             {"CROSS", "Cross"},
                                                                             {"CIRCLE", "Circle"},
                                                                             {"SQUARE", "Square"},
                                                                             {"TRIANGLE", "Triangle"},
                                                                             {"1", "1"},
                                                                             {"2", "2"},
                                                                             {"3", "3"},
                                                                             {"4", "4"}};
    const std::initializer_list<std::pair<const char*, const char*>> shoulder = {{"auto", "As detected"},
                                                                                 {"L1", "L1"},
                                                                                 {"R1", "R1"},
                                                                                 {"L2", "L2"},
                                                                                 {"R2", "R2"},
                                                                                 {"LB", "LB"},
                                                                                 {"RB", "RB"},
                                                                                 {"LT", "LT"},
                                                                                 {"RT", "RT"},
                                                                                 {"L", "L"},
                                                                                 {"R", "R"},
                                                                                 {"ZL", "ZL"},
                                                                                 {"ZR", "ZR"}};
    const std::initializer_list<std::pair<const char*, const char*>> middle = {
        {"auto", "As detected"}, {"SEL", "SEL"}, {"STA", "STA"}, {"BCK", "BCK"}, {"VW", "VW"}, {"MNU", "MNU"},
        {"SHR", "SHR"},          {"CRT", "CRT"}, {"OPT", "OPT"}, {"-", "-"},     {"+", "+"}};
    const auto row = [&](const char* key, const char* label, auto items) {
        SettingRow& r = b.choice(key, label,
                                 "What is printed on this button of your controller. It changes the icon, not what the "
                                 "button does. Menus follow at once, the game's own text after a restart. Other labels "
                                 "and colours can be written in drakan_input.ini.",
                                 items, false, pad && st.general.prompts == PromptStyle::Custom);
        r.needs = "Needs Button prompts: Custom labels (under Gameplay).";
        if (r.current < 0)
            r.currentLabel = r.currentValue; // typed in drakan_input.ini
    };
    row("input.gamepad.icon_bottom", "Bottom button", face);
    row("input.gamepad.icon_right", "Right button", face);
    row("input.gamepad.icon_left", "Left button", face);
    row("input.gamepad.icon_top", "Top button", face);
    row("input.gamepad.icon_l1", "Left shoulder", shoulder);
    row("input.gamepad.icon_r1", "Right shoulder", shoulder);
    row("input.gamepad.icon_l2", "Left trigger", shoulder);
    row("input.gamepad.icon_r2", "Right trigger", shoulder);
    row("input.gamepad.icon_select", "Left menu button", middle);
    row("input.gamepad.icon_start", "Right menu button", middle);
}

void controlsPage(gameui::SettingPage& pg, const Settings& st, const SchemaEnv& env) {
    const ControlSettings& c = st.controls;
    pg.id = "controls";
    pg.title = "Controls";
    pg.description = "Control scheme, vibration, camera pitch, mouse look, keyboard movement and gamepad.";
    // First on the page, so the modern Options screen shows it right under the game's Control scheme.
    if (!env.caps.touchControls)
        controllerLayout(pg, c, env.caps.gamepad && c.gamepadEnabled);
    Builder b{st};
    pg.sections.push_back({"Mouse", {}});
    b.sec = &pg.sections.back();
    {
        auto& row = b.choice(
            "input.general.look_mode", "Look mode",
            env.caps.directMouseLook ? "Direct writes raw mouse movement into camera pitch and player turn "
                                       "(recommended). Stick emulates the right stick."
                                     : "This disc currently uses right stick emulation for mouse look.",
            {{"direct", "Direct (raw mouse)"}, {"stick", "Right stick emulation"}}, false, env.caps.directMouseLook);
        if (!env.caps.directMouseLook) {
            row.currentValue = "stick";
            Builder::select(row);
        }
    }
    {
        char fm[48];
        std::snprintf(fm, sizeof fm, "%%.4f   (x%.2f)", static_cast<double>(c.sensX / 0.0020f));
        SettingRow& r = b.slider("input.mouse.sensitivity_x", "Mouse sensitivity",
                                 "Radians per mouse count (default 0.0020).", c.sensX, 0.0003f, 0.0100f, fm, 0.0f);
        r.logarithmic = true;
    }
    {
        SettingRow& r = b.toggle(kKeyLinkSensitivity, "Same vertical sensitivity",
                                 "Vertical (pitch) sensitivity follows the mouse sensitivity. Changing the vertical "
                                 "sensitivity on its own turns this off.");
        r.scope = SettingScope::ModernOnly;
        r.currentValue = env.linkSensitivity ? "1" : "0";
        r.on = env.linkSensitivity;
    }
    {
        char fm[48];
        std::snprintf(fm, sizeof fm, "%%.4f   (x%.2f)", static_cast<double>(c.sensY / 0.0020f));
        SettingRow& r = b.slider("input.mouse.sensitivity_y", "Vertical sensitivity", "Separate pitch sensitivity.",
                                 c.sensY, 0.0003f, 0.0100f, fm, 0.0f);
        r.logarithmic = true;
        r.linkLabel = "Same as horizontal";
        r.linkKey = kKeyLinkSensitivity;
        r.linked = env.linkSensitivity;
    }
    b.toggle("input.mouse.invert_x", "Invert horizontal look",
             "Off: mouse right turns right. On: reverses horizontal mouse movement.");
    b.toggle("input.mouse.invert_y", "Invert vertical look",
             "Off (default): mouse up looks up. On: mouse up looks down.");
    b.toggle("input.mouse.free_combat", "Free mouse combat",
             "Mouse movement turns Rynn freely during combat. See Toggle Targeting in Key Bindings for your lock-on "
             "control. The bow sight uses its own camera.");
    {
        SettingRow& r = b.slider("input.mouse.camera_follow", "Camera follow",
                                 "Turning carries the camera round Rynn at once; this sets how quickly it catches up "
                                 "as she moves (higher = stiffer, lower = smoother). 0 = the original console camera, "
                                 "which also swings round about half a second after a turn.",
                                 c.cameraFollow, 0.0f, 30.0f, "%.0f", 1.0f);
        r.zeroLabel = "Original";
    }
    b.toggle("input.mouse.pitch_persist", "Keep camera pitch",
             "The camera stays tilted where the mouse left it. Off: the game re-centres it a moment after you stop.");
    b.toggle("input.menu.inventory_mouse", "Mouse in inventory / map",
             "Moving the pointer steps the selection, the wheel switches sections, left click uses the item, right "
             "click goes back.");
    b.toggle("input.general.capture_mouse", "Capture mouse", "Hide and lock the cursor to the window while playing.");
    b.toggle("input.general.release_on_esc", "Esc releases the mouse",
             "Esc also frees the cursor by hand. Not needed: the cursor is freed automatically in menus.");
    {
        SettingRow& r = b.row("input.general.toggle_key", SettingKind::Choice, "Capture toggle key",
                              "Frees / recaptures the cursor while playing.", false, true);
        r.choices.push_back({"NONE", "None", true});
        for (const auto& k : allKeyNames())
            if (k.size() > 1 && k[0] == 'F' && k.size() <= 3)
                r.choices.push_back({k, sourceDisplayName(k), true});
        r.currentLabel = c.toggleKey.empty() || c.toggleKey == "NONE" ? std::string("None") : c.toggleKey;
        Builder::select(r);
    }

    pg.sections.push_back({"Keyboard movement", {}});
    b.sec = &pg.sections.back();
    b.toggle("input.keyboard.toggle_run", "Toggle run",
             "Press the Walk key (Left Shift by default) to switch between walking and running. Off: hold to walk. "
             "Starts running; opening a menu resets to running.");
    b.slider("input.keyboard.walk_scale", "Walk speed", "Left stick scale while walking.", c.walkScale, 0.1f, 1.0f,
             "%.2f", 0.05f);
    b.toggle("input.keyboard.strafe", "A / D strafe",
             "On foot A and D sidestep and the mouse turns Rynn (Order of the Flame). Off: A / D turn like the stock "
             "PS2 controls.");
    b.toggle("input.keyboard.curve_compensation", "Full speed on keyboard",
             "The game squares stick input; this undoes it so WASD gives full speed.");
    b.choice("input.keyboard.directional_attack", "Directional attacks",
             "When W / A / S / D with Attack makes a special move (needs a drawn melee weapon). Hold modifier: only "
             "while the Directional attack key (Left Alt by default) is held, so Rynn keeps walking and strafing "
             "through ordinary attacks. Tap: press the movement key together with Attack. Always: whenever a "
             "movement key is held (no moving attacks). Arrow keys only: never from W / A / S / D.",
             {{"modifier", "Hold modifier"},
              {"tap", "Tap direction with attack"},
              {"always", "Always"},
              {"off", "Arrow keys only"}});

    pg.sections.push_back({"Arokh", {}});
    b.sec = &pg.sections.back();
    {
        const bool mouseSteer = c.dragonMode != "stick" && c.lookMode == LookMode::Direct;
        b.choice("input.mouse.dragon_mode", "Arokh steering",
                 "Mouse: moving the mouse turns and pitches Arokh at once by a fixed angle per count, like looking "
                 "round on foot (no dead zone, no speed limit, no drift after you stop); W / S fly forward / slow "
                 "down, Space climbs, Ctrl / C dives. Right stick emulation: the mouse drives the game's right stick "
                 "as on the PS2 (turns build up and coast). A controller's right stick always steers natively.",
                 {{"mouse", "Mouse (PC)"}, {"stick", "Right stick emulation"}}, false, env.caps.directMouseLook);
        char fm[48];
        std::snprintf(fm, sizeof fm, "x%%.2f   (%.4f rad / count)", static_cast<double>(c.sensX * c.dragonScale));
        SettingRow& s = b.slider("input.mouse.dragon_sensitivity", "Arokh mouse sensitivity",
                                 "Multiplies the mouse sensitivity while you steer Arokh (1 = the same turn per "
                                 "count as on foot).",
                                 c.dragonScale, 0.25f, 4.0f, fm, 0.0f, mouseSteer);
        s.logarithmic = true;
        s.needs = "Needs Arokh steering: Mouse and Look mode: Direct.";
        SettingRow& sm = b.slider("input.mouse.dragon_smoothing", "Arokh mouse smoothing",
                                  "Spreads each mouse movement over this many milliseconds, for a softer flight "
                                  "line. Every count still arrives. 0 = raw: Arokh turns on the same frame.",
                                  c.dragonSmoothing, 0.0f, 150.0f, "%.0f ms", 5.0f, mouseSteer);
        sm.zeroLabel = "Off (raw)";
        sm.needs = "Needs Arokh steering: Mouse and Look mode: Direct.";
        b.toggle("input.mouse.dragon_camera_carry", "Arokh camera follows the mouse",
                 "The view behind Arokh turns with him on the same frame as the mouse. Off: the game's flight camera "
                 "swings round after him about half a second later.",
                 false, mouseSteer)
            .needs = "Needs Arokh steering: Mouse and Look mode: Direct.";
        b.toggle("input.keyboard.dragon_strafe", "A / D strafe on Arokh",
                 "A and D slide Arokh sideways while the mouse turns him, as on foot, in the air and on the ground, "
                 "with either steering mode. Off: A and D turn him (the PS2 mapping).",
                 false, c.strafeKeys)
            .needs = "Needs A / D strafe on.";
    }

    pg.sections.push_back({"Gamepad", {}});
    b.sec = &pg.sections.back();
    b.toggle("input.gamepad.enabled", "Use gamepad",
             env.caps.touchControls ? "Use a connected controller alongside the touch controls."
                                    : "Play with a connected controller next to keyboard and mouse: Xbox, PlayStation, "
                                      "Switch, Stadia and other USB or Bluetooth pads.",
             false, env.caps.gamepad);
    b.choice("input.gamepad.layout", "On-foot stick layout",
             "Twin-stick: left stick moves and strafes, right stick turns Rynn and looks up or down. "
             "Turning uses the Camera follow setting. Automatic uses twin-stick in Order of the Flame and the "
             "native controller scheme in other campaigns.",
             {{"auto", "Automatic"}, {"native", "Native"}, {"twin_stick", "Twin-stick"}}, false,
             env.caps.gamepad && c.gamepadEnabled)
        .needs = "Needs Use gamepad.";
    const bool pad = env.caps.gamepad && c.gamepadEnabled;
    if (!env.caps.touchControls)
        b.slider("input.gamepad.deadzone", "Stick dead zone", "Ignore small stick movements.", c.gamepadDeadzone, 0.0f,
                 0.5f, "%.2f", 0.01f, pad)
            .needs = "Needs Use gamepad.";
    b.choice(
         "input.gamepad.directional_attack", "Stick directional attacks",
         "When the left stick with Attack makes a special move (needs a drawn melee weapon), so the thumb stays "
         "on the stick instead of moving to the D-pad. Hold modifier: while the directional attack modifier is "
         "held, the left stick works as the D-pad. Rynn stands, and every Attack goes in the direction the stick "
         "points, also when you change direction between attacks. Release the modifier to move again. Tap: push "
         "the stick together with Attack. Always: whenever the stick is pushed. D-pad only: the original controls.",
         {{"modifier", "Hold modifier"}, {"tap", "Tap stick with attack"}, {"always", "Always"}, {"off", "D-pad only"}},
         false, pad)
        .needs = "Needs Use gamepad.";
    SettingRow& modifier =
        b.choice("input.gamepad.directional_modifier", "Directional attack modifier",
                 "Hold this modifier to turn the left stick into the attack direction, then press Attack as usual. "
                 "The modifier keeps its own job (L2 is Next Target in controller scheme A, so the move also faces "
                 "the target).",
                 {{"L2", "L2 / LT"}, {"R2", "R2 / RT"}, {"L1", "L1 / LB"}, {"NONE", "None"}}, false,
                 pad && c.padDirectionalAttack == "modifier");
    modifier.needs = "Needs Use gamepad and Stick directional attacks set to Hold modifier.";
    if (modifier.current < 0)
        modifier.currentLabel = c.padDirectionalModifier; // a custom combination from drakan_input.ini
    b.toggle("input.gamepad.stick_click_crouch", "L3 crouches",
             "Click the left stick to crouch on foot, so a crouch or a dodge on the move keeps your thumb on the "
             "stick. The original Crouch button still works.",
             false, pad)
        .needs = "Needs Use gamepad.";
    if (!env.caps.touchControls) {
        b.toggle("input.gamepad.quick_bar_stick", "Right stick browses quick items",
                 "While you hold Quick Inventory, push the right stick left or right to step through the quick items "
                 "(hold it to keep stepping). Release Quick Inventory to use the highlighted item: a weapon is drawn, "
                 "or put away when it is already in Rynn's hand, and a consumable is used. The bar then closes. While "
                 "you hold the bar, its other step and confirm buttons do nothing.",
                 false, pad)
            .needs = "Needs Use gamepad.";
        SettingRow& combo =
            b.choice("input.gamepad.debug_menu_combo", "Debug menu shortcut",
                     "Buttons to hold together for half a second to open or close the developer debug menu (Gameplay > "
                     "Developer must be on).",
                     {{"L3+R3", "L3 + R3 (both stick clicks)"}, {"SELECT+R3", "Select + R3"}, {"NONE", "Off"}}, false,
                     pad && !env.caps.unavailableSettings.contains("general.debug_menu"));
        combo.needs = "Needs Use gamepad and the developer debug menu.";
        if (combo.current < 0)
            combo.currentLabel = c.debugMenuCombo; // a custom combination from drakan_input.ini
        buttonLabels(pg, st, pad);
    }
}

void gameplayPage(gameui::SettingPage& pg, const Settings& st, const SchemaEnv& env) {
    const GeneralSettings& g = st.general;
    const HostCaps& caps = env.caps;
    pg.id = "gameplay";
    pg.title = "Gameplay";
    pg.description =
        "Start-up, button prompts, language, the modern menus, bow combat, dual wielding and the narration "
        "subtitles.";
    Builder b{st};
    pg.sections.push_back({"Game", {}});
    b.sec = &pg.sections.back();
    b.toggle("general.skip_memcard_warning", "Skip memory card warning",
             "Dismiss the start-up memory card message automatically. Saves are written to a folder next to the game.");
    b.toggle("general.skip_intro_videos", "Skip startup logo",
             caps.touchControls ? "Skip the startup logo movie. New Game intros still play. Tap Skip during "
                                  "playback to skip a movie. Takes effect after a restart."
                                : "Skip the startup logo movie. New Game intros still play. Press Esc during playback "
                                  "to skip a movie. Takes effect after a restart.",
             true);
    if (!caps.touchControls)
        b.choice("general.ui_prompts", "Button prompts",
                 "Which buttons the game shows in its text, help pictures and menus. Keyboard and mouse follows your "
                 "key bindings. Automatic shows the buttons of the controller that is connected when the game starts, "
                 "or your keys without one. The other choices always show that controller, and Custom labels shows "
                 "what you set under Controls > Controller button labels. Takes effect after a restart; the modern "
                 "menus follow at once.",
                 {{"keyboard", "Keyboard and mouse"},
                  {"auto", "Automatic (connected controller)"},
                  {"xbox", "Xbox icons"},
                  {"xbox360", "Xbox 360 icons"},
                  {"ps5", "PlayStation 5 icons"},
                  {"ps4", "PlayStation 4 icons"},
                  {"ps3", "PlayStation 3 icons"},
                  {"ps2", "PlayStation 2 icons (original)"},
                  {"switch", "Nintendo Switch icons"},
                  {"stadia", "Google Stadia icons"},
                  {"steam", "Steam icons"},
                  {"custom", "Custom labels"}},
                 true, caps.promptStyle);
    {
        SettingRow& r = b.choice("general.language", "Language",
                                 "Text, voices and menus come from the matching disc language tree. Takes effect "
                                 "after a restart.",
                                 {{"english", "English"},
                                  {"french", "Fran\xC3\xA7"
                                             "ais"},
                                  {"german", "Deutsch"},
                                  {"italian", "Italiano"},
                                  {"spanish", "Espa\xC3\xB1ol"}},
                                 true, caps.languageSelect);
        r.currentLabel = r.current >= 0 ? r.choices[static_cast<size_t>(r.current)].label : std::string("English");
    }
    if (!caps.touchControls)
        b.choice(
            "general.inventory_screen", "Inventory screen",
            "Modern: the Tab inventory as a full-screen PC menu over the live world (mouse, keyboard and gamepad). "
            "Original: the game's own screen. The I strip and the M map keep their views. Takes effect the next "
            "time the inventory opens.",
            {{"modern", "Modern"}, {"native", "Original"}});
    b.choice("general.pause_menu", "Pause menu",
             "Modern shows your status and options over the world. Original keeps the game's pause menu. "
             "Open PC Menu with P or the top face button for objectives, character stats, PC Settings and "
             "quit choices.",
             {{"modern", "Modern"}, {"native", "Original"}});
    b.choice("general.save_menu", "Save / load screens",
             "Modern: Save Game and Load Game as a PC slot browser with large previews of each save. Original: the "
             "game's own slot screens. Takes effect the next time a save or load screen opens.",
             {{"modern", "Modern"}, {"native", "Original"}});
    if (!caps.touchControls)
        b.choice("general.title_menu", "Title menu",
                 "Modern combines the PC and game menus. Original keeps the game's title screen and adds "
                 "shortcuts for Co-op (C), Multiplayer (M), Switch Campaigns (G) and PC Menu (P) where "
                 "available. The change takes effect on the title screen.",
                 {{"modern", "Modern"}, {"native", "Original"}});

    b.toggle("general.show_issue_reporting", "Show Report an Issue",
             "Show the reporting shortcut in the title, pause and PC settings menus. Crash prompts remain available.");

    pg.sections.push_back({"Combat", {}});
    b.sec = &pg.sections.back();
    b.toggle("general.dual_wield", "Dual wielding",
             "Use a second one-handed weapon while Rynn holds one and it goes to her left hand instead of a shield "
             "(the inventory shows Equip Left Hand). Her strikes then alternate hands: every second strike in a combo "
             "is the same swing done left-handed. Use it again to put it away. Turning this off puts the left-hand "
             "weapon back in inventory when play resumes.");
    b.choice(
        "input.mouse.bow_aim", "Bow combat",
        "Order of the Flame (default): hold Attack to draw and aim, then release to shoot. Rynn can move and jump "
        "while aiming. Alternate Attack opens the zoomed sight. Original: press Attack to shoot, using the original "
        "zoomed sight. Modern: hold to aim with the original zoomed sight.",
        {{"ootf", "Order of the Flame"}, {"native", "Original (PS2)"}, {"modern", "Modern (hold to aim)"}});

    pg.sections.push_back({"Performance", {}});
    b.sec = &pg.sections.back();
    {
        SettingRow& r = b.choice(
            "general.cpu_affinity", "CPU cores",
            "How much of your computer's processor the game is allowed to use. Leave it on Automatic unless you have "
            "a reason to change it. Choosing fewer cores can stop the game from slowing down other programs you have "
            "open, and on some newer processors it can make the game run more smoothly. Takes effect the next time "
            "you start the game.",
            {{"auto", "Automatic (recommended)"},
             {"cores:4", "Use 4 cores"},
             {"cores:6", "Use 6 cores"},
             {"cores:8", "Use 8 cores"},
             {"cores:12", "Use 12 cores"},
             {"cores:16", "Use 16 cores"}},
            true);
        if (r.current < 0)
            r.currentLabel = gameui::settingsText("Custom") + " (" + r.currentValue + ")";
    }

    {
        std::string help =
            "Where the 3D shapes of the game are worked out before they are drawn. Processor: on the processor, as "
            "the game always did. Graphics card: on the graphics card, which takes work off the processor and can "
            "raise the frame rate in busy scenes. Automatic: the graphics card where it has been checked to give "
            "exactly the same picture, the processor everywhere else. The picture is the same either way and you can "
            "switch back at any time; no restart is needed.";
        SettingRow& r = b.choice("video.vertex_processing", "Vertex processing", std::move(help),
                                 {{"cpu", "Processor (original)"}, {"gpu", "Graphics card"}, {"auto", "Automatic"}});
        if (r.current < 0)
            r.current = 0;
        if (!caps.vertexProcessingGpu)
            r.needs = "This renderer or graphics card cannot do it yet: the processor is used whatever is chosen.";
        else if (!caps.vertexProcessingStatus.empty())
            r.needs = caps.vertexProcessingStatus;
    }

    if (!caps.touchControls) {
        pg.sections.push_back({"Developer", {}});
        b.sec = &pg.sections.back();
        b.toggle(
            "general.debug_menu", "Developer debug menu",
            "The game's own debug menu, left in the disc by its developers: cheats (invincible, fly, level up, "
            "spells, health), teleport, and render and profiling switches. F3 opens and closes it during play; Up / "
            "Down pick an option, Left / Right change it, Enter runs it, PgUp / PgDn turn the page. Changes made "
            "there can break a game in progress, so save first.");
        b.toggle("general.ootf_debug_gold", "Allow Increase Gold in Order of the Flame",
                 "Enable the Increase Gold command in the developer debug menu for Order of the Flame.");
    }

    pg.sections.push_back({"Subtitles", {}});
    b.sec = &pg.sections.back();
    b.toggle("subtitles.narration", "Narration subtitles",
             "Show subtitles for the intro and ending narration. Spoken dialogue in the levels uses the game's own "
             "Options > Audio > Show Subtitles switch.");
    b.scaleChoice("subtitles.size", "Subtitle size", "Size of the narration subtitles. Auto follows the window height.",
                  st.subtitles.size,
                  {{0.0f, "Auto"}, {0.75f, "75%"}, {1.0f, "100%"}, {1.25f, "125%"}, {1.5f, "150%"}, {2.0f, "200%"}},
                  st.subtitles.narration)
        .needs = "Needs narration subtitles.";
    b.scaleChoice("subtitles.dialogue_scale", "Dialogue subtitle size",
                  "Size of the in-game dialogue subtitles. Uses the game's bitmap font, including font packs.",
                  st.subtitles.dialogueScale,
                  {{0.75f, "75%"}, {1.0f, "100%"}, {1.15f, "115%"}, {1.25f, "125%"}, {1.4f, "140%"}});

    pg.sections.push_back({"This menu", {}});
    b.sec = &pg.sections.back();
    {
        b.scaleChoice("general.modern_text_scale", "Modern UI text size",
                      "Text size in modern menus and the modern HUD. Menus use the new size the next time they open.",
                      g.modernTextScale,
                      {{0.75f, "75%"}, {1.0f, "100%"}, {1.15f, "115%"}, {1.25f, "125%"}, {1.4f, "140%"}});
        b.choice("general.ui_font", "UI font",
                 "Use the built-in typeface, the game's bitmap font, or a TrueType file set with "
                 "ui_font_path in drakan.ini.",
                 {{"builtin", "Built-in"}, {"game", "Game bitmap"}, {"custom", "Custom TrueType"}});
        auto& fontPath = b.row("general.ui_font_path", SettingKind::Info, "Custom font file",
                               "Set ui_font_path in drakan.ini and restart the game.", false, g.uiFont == "custom");
        fontPath.text = g.uiFontPath.empty() ? "Set in drakan.ini" : g.uiFontPath;
        SettingRow& r = b.scaleChoice(
            "general.settings_ui_scale", "Menu size", "Size of this settings menu. Auto follows the window height.",
            g.uiScale,
            {{0.0f, "Auto"}, {0.75f, "75%"}, {1.0f, "100%"}, {1.25f, "125%"}, {1.5f, "150%"}, {2.0f, "200%"}});
        r.scope = SettingScope::OverlayOnly; // the F1 overlay's own size
    }
}

bool parseSize(const std::string& v, int& w, int& h) {
    const size_t x = v.find_first_of("xX");
    if (x == std::string::npos)
        return false;
    char* e = nullptr;
    const long a = std::strtol(v.c_str(), &e, 10);
    if (e != v.c_str() + x)
        return false;
    const char* p = v.c_str() + x + 1;
    const long b = std::strtol(p, &e, 10);
    if (e == p || *e || a <= 0 || b <= 0)
        return false;
    w = static_cast<int>(a);
    h = static_cast<int>(b);
    return true;
}

} // namespace

std::vector<gameui::BindingLayerView> buildBindingViews(const Settings& s) {
    std::vector<gameui::BindingLayerView> out;
    for (int li = 0; li < 2; ++li) {
        const bool game = li == 0;
        const BindingLayer& layer = game ? s.controls.game : s.controls.menu;
        const auto& defs = game ? gameActions() : menuActions();
        gameui::BindingLayerView v;
        v.id = game ? "game" : "menu";
        v.title = game ? "Gameplay keys" : "Menu keys";
        v.description = game
                            ? "Keys and mouse buttons while playing. Amber: a key used for several actions; red: a key "
                              "the port reserves."
                            : "Active whenever the game is not in gameplay: title, pause, inventory, cutscenes. Esc "
                              "normally gives Circle and Start together (back, and resume from the pause menu).";
        std::map<std::string, std::vector<std::string>> bySource;
        for (const auto& l : layer.lines) {
            bySource[l.source] = l.actions;
            v.sources.push_back({l.source, l.actions});
        }
        auto labelOf = [&](const std::string& id) -> std::string {
            for (const auto& d : defs)
                if (id == d.id)
                    return actionLabel(d);
            return id;
        };
        for (const ActionDef& d : defs) {
            if (v.groups.empty() || v.groups.back().title != d.group)
                v.groups.push_back({d.group, {}});
            gameui::BindingAction a;
            a.id = d.id;
            a.label = gameui::settingsText(actionLabel(d));
            if (const char* air = game ? actionLabelOnArokh(d) : nullptr)
                a.label += " (" + gameui::settingsText("on Arokh:") + " " + gameui::settingsText(air) +
                           ")"; // the game's flight table differs for this button
            std::string hint = gameui::settingsText(d.hint ? d.hint : "");
            if (game && d.id && padCommand(d.id, 0, PadMode::OnFoot) && std::string_view(d.id) != "R3") {
                hint += " " + gameui::settingsText("in controller scheme") + " " +
                        controllerSchemeLetter(controllerScheme());
                hint += " " + gameui::settingsText("(the game's Options > Controls)");
                if (padCommand(d.id, controllerScheme(), PadMode::OnFoot) == 0x4009)
                    hint += ". " + gameui::settingsText("On foot, tap to use or hold to call Arokh");
                if (const char* air = actionLabelOnArokh(d))
                    hint += ". " + gameui::settingsText("On Arokh:") + " " + gameui::settingsText(air);
            }
            a.hint = std::move(hint);
            for (const std::string& src : layer.sourcesFor(d.id)) {
                gameui::BindingSlot sl;
                sl.source = src;
                sl.display = sourceDisplayName(src);
                for (const std::string& other : bySource[src])
                    if (other != d.id)
                        sl.alsoBoundTo.push_back(labelOf(other));
                sl.reserved = reservedReason(src, s.controls.toggleKey);
                a.slots.push_back(std::move(sl));
            }
            v.groups.back().actions.push_back(std::move(a));
        }
        out.push_back(std::move(v));
    }
    return out;
}

gameui::SettingsSchema buildSettingsSchema(const Settings& s, const SchemaEnv& env) {
    gameui::SettingsSchema sc;
    sc.touchControls = env.caps.touchControls;
    sc.pages.resize(4);
    displayPage(sc.pages[0], s, env);
    audioPage(sc.pages[1], s, env);
    controlsPage(sc.pages[2], s, env);
    gameplayPage(sc.pages[3], s, env);
    if (env.mods)
        sc.pages.push_back(buildModsPage(*env.mods));
    if (env.caps.touchControls) {
        auto& controls = sc.pages[2];
        controls.description = "Drag the left control to move. Swipe the right side to look. Hold Crouch by movement. "
                               "Tap Lock to target and Cycle to switch targets.";
        std::erase_if(controls.sections, [](const auto& section) {
            return section.title == "Mouse" || section.title == "Keyboard movement" || section.title == "Arokh";
        });
    } else {
        sc.bindings = buildBindingViews(s);
    }
    for (auto& layer : sc.bindings) {
        for (auto& group : layer.groups)
            std::erase_if(group.actions,
                          [&](const auto& action) { return env.caps.unavailableBindingActions.contains(action.id); });
        std::erase_if(layer.groups, [](const auto& group) { return group.actions.empty(); });
    }
    sc.bindingSlots = 3;
    for (auto& page : sc.pages)
        for (auto& section : page.sections)
            for (auto& row : section.rows)
                if (env.caps.unavailableSettings.contains(row.key))
                    row.enabled = false;
    return sc;
}

bool applySettingChange(Settings& s, bool& link, const std::string& key, const std::string& value) {
    if (key == kKeyLinkSensitivity) {
        link = value == "1";
        if (link)
            s.controls.sensY = s.controls.sensX;
        return true;
    }
    if (key == kKeyWindowSize || key == kKeyWindowCustom) {
        int w = 0, h = 0;
        if (!parseSize(value, w, h))
            return false;
        s.video.windowWidth = w;
        s.video.windowHeight = h;
        return true;
    }
    if (!setSettingValue(s, key, value))
        return false;
    if (key == "input.mouse.sensitivity_x" && link)
        s.controls.sensY = s.controls.sensX;
    else if (key == "input.mouse.sensitivity_y" && std::fabs(s.controls.sensY - s.controls.sensX) > 1e-6f)
        link = false;
    return true;
}

} // namespace dsettings
