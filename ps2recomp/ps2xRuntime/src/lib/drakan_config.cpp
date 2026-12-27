#include "drakan_config.h"
#include "drakan_text.h"

#include <atomic>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace drakan_cfg {
int compareNoCase(const char* a, const char* b) {
    for (;; ++a, ++b) {
        const int ca = static_cast<unsigned char>(drakan_text::lowerAscii(*a)),
                  cb = static_cast<unsigned char>(drakan_text::lowerAscii(*b));
        if (ca != cb || !ca)
            return ca - cb;
    }
}

namespace {
struct Entry {
    const char *section, *key, *def, *comment;
};

// Defaults written to a fresh drakan.ini (and appended to an existing one when missing). Order = file order.
constexpr Entry kEntries[] = {
    {"video", "fov", "80", "field of view: horizontal degrees at 4:3, 60 .. 120; 80 original; live (env DRAKAN_FOV)"},
    {"general", "skip_memcard_warning", "1",
     "auto-dismiss the memory card warning (Press X to continue) at boot; card emulation is untouched"},
    {"general", "skip_intro_videos", "0",
     "skip the startup logo movie (Esc skips the logo or a New Game intro during playback). Takes effect after a "
     "restart"},
    {"general", "settings_revision", "1",
     "written by the game: which one-time changes of old defaults this file has had; leave it as it is"},
    {"general", "iso", "",
     "path of the game disc image (.iso). Empty = look for 'Drakan*.iso' next to the exe, then in the parent folders "
     "(env DRAKAN_ISO)"},
    {"general", "elf", "",
     "path of the extracted boot ELF, SCES_500.06 or SCUS_971.28 (optional). Empty = read it straight from the disc "
     "image (env DRAKAN_ELF)"},
    {"general", "ui_prompts", "keyboard",
     "button prompts in the game's text: keyboard (keys and mouse), auto (the controller connected at start, else the "
     "keyboard), ps2 (the original pictures), xbox, xbox360, ps5, ps4, ps3, switch, stadia, steam, or custom (your own "
     "labels, drakan_input.ini [gamepad] icon_*); needs a restart (env DRAKAN_UI_PROMPTS=0|1)"},
    {"general", "language", "english",
     "english | french | german | italian | spanish: language tree of the disc to load; needs a restart (env "
     "DRAKAN_LANG)"},
    {"general", "cpu_affinity", "auto",
     "which logical processors the game may use: auto (let Windows choose) | cores:<n> (the first n) | a hex mask "
     "such as 0xFFF (the first 12); needs a restart (env DRAKAN_CPU_AFFINITY)"},
    {"general", "heap_extend", "1",
     "1 = when the game's memory (the 32 MB of the PlayStation 2) is full, it continues in more memory of the PC, up "
     "to "
     "extended_heap_mb; large levels (converted Order of the Flame levels) no longer run out. Unused memory costs "
     "nothing. 0 = the original 32 MB; needs a restart (env DRAKAN_HEAP_EXTEND)"},
    {"general", "extended_heap_mb", "224",
     "megabytes of PC memory the game may use beyond the original 32 MB, 0 .. 224 (224 = the most); 0 = none, as the "
     "PlayStation 2; needs a restart (env DRAKAN_EXTENDED_HEAP_MB)"},
    {"general", "terrain_page_pool", "1",
     "only with heap_extend = 0: 1 = the ground's drawing data goes to the extra memory so large levels do not run "
     "the game's memory out; 0 = all in the original 32 MB; needs a restart (env DRAKAN_TERRAIN_PAGE_POOL)"},
    {"general", "terrain_wide_chunks", "0",
     "1 = the ground may be read in pieces of up to 32 textures instead of 9; only a level pack converted for it "
     "draws with fewer pieces, and such a pack turns it on by itself; 0 = as the PlayStation 2; needs a restart (env "
     "DRAKAN_TERRAIN_WIDE_CHUNKS)"},
    {"general", "pause_when_unfocused", "0",
     "1 = pause the game and its audio while the window is not in the foreground (or minimised); 0 = keep running at "
     "normal speed (env DRAKAN_PAUSE_UNFOCUSED)"},
    {"general", "console", "0",
     "1 = open a console window with the log (QuickEdit disabled); 0 = no console, the log goes to drakan.log next to "
     "the exe (env DRAKAN_CONSOLE)"},
    {"general", "quit_exits", "1",
     "1 = Quit in the pause menu (after the confirmation) closes the game and returns to the desktop; 0 = the original "
     "behaviour, back to the title menu (env DRAKAN_QUIT_EXITS)"},
    {"general", "resume_on_close", "0",
     "F1 during gameplay pauses through the game's own pause menu and opens the settings over it; 1 = closing the "
     "settings also resumes the game, 0 = leave the pause menu open (env DRAKAN_RESUME_ON_CLOSE)"},
    {"general", "save_pages", "4",
     "Load Game / Save Game: number of pages of four slots (1 = the original four slots, 4 = 16 slots); Next / Back "
     "buttons, PgUp / PgDn and L1 / R1 switch pages; page 1 = the original save folders (env DRAKAN_SAVE_PAGES)"},
    {"general", "save_pack_check", "1",
     "1 = Load Game refuses a save made with another build of a mod pack whose saved classes or objects changed (such "
     "a save can stall or break the game); 0 = load such saves anyway (keep a copy of the save; a missing pack is "
     "still refused) (env DRAKAN_SAVE_PACK_CHECK)"},
    {"general", "model_cache_mb", "auto",
     "memory the game keeps for loaded models before it drops the least recently used ones and reads them from the "
     "disc again: auto = 16 MB when heap_extend is on, else the level's own budget; 0 = the level's own budget (5.4 MB "
     "on the disc); 1 .. 64 MB (PAL only; env DRAKAN_MODEL_CACHE_MB)"},
    {"general", "animation_cache_mb", "auto",
     "the same for loaded animations: auto = 8 MB when heap_extend is on, else the level's own budget; 0 = the level's "
     "own budget (2 MB on the disc); 1 .. 64 MB (PAL only; env DRAKAN_ANIMATION_CACHE_MB)"},
    {"general", "ai_run_max", "8",
     "how many creatures may fight and move on their own at once; farther ones wait until one is free: 0 = the "
     "level's own number (4 on the disc), up to 64; never fewer than the level's own (PAL only; env "
     "DRAKAN_AI_RUN_MAX)"},
    {"general", "game", "ask",
     "which game the title menu starts: ask (the title menu offers Drakan and, when an Order of the Flame campaign "
     "pack "
     "is installed, Drakan: Order of the Flame) | d2 (Drakan: The Ancients' Gates) | d1 (Drakan: Order of the Flame, "
     "needs a pack with campaign = \"ootf\" in its mod.toml); d1 / d2 skip the game choice, keep the campaign saves "
     "apart and make New Game start the chosen game's first level (env DRAKAN_GAME)"},
    {"general", "title_quit", "1",
     "1 = the title menu gets a Quit entry below Credits (asks for confirmation, then closes the game); 0 = the "
     "original four entries (env DRAKAN_TITLE_QUIT)"},
    {"general", "check_for_updates", "0",
     "1 = the modern Windows and Linux title menus check GitHub for a newer Drakan PC release; 0 = off "
     "(env DRAKAN_CHECK_FOR_UPDATES)"},
    {"general", "settings_ui_scale", "auto", "size of the F1 settings menu: auto (by window height) or 0.75 .. 2.5"},
    {"general", "modern_text_scale", "1.0", "text size in modern menus and HUD: 0.75 .. 1.40"},
    {"general", "ui_font", "builtin", "host UI font: builtin | game | custom"},
    {"general", "ui_font_path", "", "TrueType file for ui_font = custom, relative to drakan.ini or an absolute path"},
    {"general", "show_issue_reporting", "1", "Show Report an Issue in the PC menus"},
    {"general", "deep_logging", "0",
     "1 = record detailed diagnostics for Report an Issue after restarting. Set back to 0 after reproducing the "
     "issue."},
    {"general", "dual_wield", "0",
     "1 = using a second one-handed weapon while Rynn holds one puts it in her left hand (instead of a shield); her "
     "strikes then alternate hands. 0 = original, one weapon (env DRAKAN_DUAL_WIELD)"},
    {"general", "debug_menu", "0",
     "1 = F3 opens the game's developer debug menu during play (cheats, teleport, render and profiling switches); 0 = "
     "off (env DRAKAN_DEBUG_MENU)"},
    {"general", "ootf_debug_gold", "0",
     "1 = allow Increase Gold in the Order of the Flame debug menu (env DRAKAN_OOTF_DEBUG_GOLD)"},

    {"video", "renderer", "webgpu",
     "webgpu = the shared GPU renderer (default; Vulkan first, then D3D12 on Windows / OpenGL on Linux), vulkan = the "
     "same renderer held to Vulkan, d3d11 = Direct3D 11 (Windows; DLSS and DXR ray tracing), sw = slow reference "
     "software renderer (env PS2X_GS)"},
    {"video", "scale", "auto",
     "internal resolution multiplier 1..8; auto follows the fitted picture height and uses 1x on Direct3D 11 "
     "shared-memory GPUs (env PS2X_GS_SCALE)"},
    {"video", "aspect",
#if defined(__ANDROID__)
     "auto",
#else
     "4:3",
#endif
     "4:3 (original) | 16:9 | 21:9 | auto (= the window's shape): the 3D world gets a wider field of view, menus / "
     "movies / loading screens stay 4:3 | native | stretch (env DRAKAN_WS_ASPECT / PS2X_ASPECT)"},
    {"video", "hud_scale", "auto",
     "size of the HUD, in-game text and subtitle bar: auto (follows the output size) or 0.5 .. 1.5 (1.0 = the original "
     "4:3 size); clusters shrink towards their nearest screen edge (env DRAKAN_HUD_SCALE)"},
    {"video", "hud_aspect_correct", "1",
     "1 = HUD and in-game panels keep their 4:3 proportions in widescreen (full-width fades stay full width), 0 = they "
     "stretch with the picture (env DRAKAN_HUD_ASPECT)"},
    {"video", "smooth_menu_highlight", "1",
     "1 = soften the checkerboard fire effect of the highlighted menu entry (New Game, OK ...) like a TV did, 0 = raw "
     "PS2 output (env DRAKAN_SMOOTH_HIGHLIGHT)"},
    {"video", "window_width", "1280", "initial window size in pixels (windowed mode)"},
    {"video", "window_height", "960", ""},
    {"video", "fullscreen", "0",
     "1 = start in borderless fullscreen; Alt+Enter or F11 toggles at runtime (env DRAKAN_FULLSCREEN)"},
    {"video", "vsync", "1",
     "1 = show each frame in step with the display refresh (even motion, no tearing, low processor use; with "
     "tick_snap the world moves by whole refreshes); 0 = show frames as soon as they are ready (can tear; see "
     "frame_limit) (env DRAKAN_VSYNC)"},
    {"video", "filter", "game",
     "texture filtering: game = as the TEX1 register of each draw asks, point = force nearest, bilinear = force linear "
     "(env DRAKAN_FILTER)"},
    {"video", "deinterlace", "weave",
     "weave = show the finished frame as stored (sharp, default), bob = one field per vsync, blend = vertical 2-tap "
     "(env DRAKAN_DEINTERLACE)"},
    {"video", "flicker_filter", "0",
     "1 = keep the anti-flicker blend of the game (blurs the image), 0 = off (env DRAKAN_FLICKER_FILTER)"},
    {"video", "sharp_present",
#if defined(__ANDROID__)
     "0",
#else
     "1",
#endif
     "1 = area-average downscale / sharp-bilinear upscale in the final blit, 0 = plain bilinear (env "
     "DRAKAN_SHARP_PRESENT)"},
    {"video", "brightness", "1.0",
     "brightness multiplier for the game picture (0.5 to 1.5; PC Settings > Display > Picture changes it live)"},
    {"video", "contrast", "1.0",
     "contrast around mid-gray for the game picture (0.5 to 1.5; PC Settings > Display > Picture changes it live)"},

    {"video", "show_fps", "0",
     "FPS counter: 0 = off, 1 = simple (game fps, presented fps, frame time), 2 = detailed (+ 1% low, worst frame, CPU "
     "load, GPU); F2 cycles it in game (env DRAKAN_SHOW_FPS)"},
    {"video", "fps_position", "top-left",
     "corner of the FPS counter: top-left | top-right | bottom-left | bottom-right (env DRAKAN_FPS_POSITION)"},
    {"video", "frame_limit", "auto",
     "most frames shown per second: auto = one per display refresh while vsync is off, nothing more with vsync on "
     "(even motion, low processor use) | 0 = off (the game draws as fast as it can: high processor use, uneven torn "
     "frames with vsync off) | 30 .. 240 = that many; does not change the game's speed (env DRAKAN_FRAME_LIMIT)"},
    {"video", "world_rate", "uncapped",
     "uncapped = default (no fixed world FPS limit), 60 = up to 60 FPS, 30 = original cadence; CPU optimizations apply "
     "to all modes; restart required (env DRAKAN_WORLD_RATE)"},
    {"video", "tick_snap", "1",
     "1 = with vsync or frame_limit = auto, advance the world by whole display refreshes per frame (smooth motion; "
     "total game time unchanged); restart required (env DRAKAN_TICK_SNAP)"},
    {"video", "frame_queue", "0",
     "experimental: 1 = the game's per-frame picture read-back and its display commits no longer stop the game "
     "thread (steadier frame times; the game sees that small read-back picture one frame late); 0 = original; "
     "restart required (env PS2X_FRAME_QUEUE=1 with PS2X_READBACK=late)"},
    {"video", "flip_on_submit", "0",
     "1 = show each finished frame as soon as the game hands it over; 0 = original (the frame may wait for the "
     "game's own 60 Hz display tick, which can hold heavy scenes at exactly 60 fps); world_rate = uncapped only; "
     "restart required (env DRAKAN_FLIP_ON_SUBMIT)"},
    {"video", "anisotropic", "16", "anisotropic filtering: 1 = off, 2, 4, 8, 16 (env GSR_ANISO)"},
    {"video", "hardware_texture_filter", "1",
     "1 = the bilinear taps of texture filtering are done by the texture unit (the same picture, faster); 0 = by the "
     "shader as before (env GSR_HW_FILTER)"},
    {"video", "texture_upscale", "auto",
     "texture upscaling: 1 = off, 2, 4, 8, auto (internal scale 2-3 -> 2x, 4+ -> 4x) (env GSR_TEXUP)"},
    {"video", "texture_upscale_filter", "default",
     "default (xBRZ for pixel art / UI, smooth for photographic) | xbrz | smooth (env GSR_TEXUP_FILTER)"},
    {"video", "mip_bias", "auto",
     "texture LOD bias, negative = sharper; auto = -log2(internal scale) (env GSR_MIPBIAS)"},
    {"video", "foliage_wind", "off",
     "experimental wind in the vegetation, render only, nothing is saved: off | grass (grass, flowers and ferns bend "
     "in the wind and away from the player) | all (also the leaves of trees, trunks and branches stay still; 1 = all) "
     "| classic (whole trees lean, the first version) (env DRAKAN_FOLIAGE_WIND)"},
    {"video", "foliage_wind_strength", "1.0",
     "how far foliage leans and how hard the gusts blow, 0.25 .. 2 (env DRAKAN_FOLIAGE_STRENGTH)"},
    {"video", "vertex_processing", "auto",
     "where the 3D shapes of the game are worked out: cpu = on the processor, as the game always did | gpu = on the "
     "graphics card (takes work off the processor) | auto = the graphics card where it is proven to give the same "
     "picture, the processor elsewhere. Both give the same picture and the setting applies while the game runs (env "
     "DRAKAN_VERTEX_PROCESSING)"},
    {"video", "lod_distance", "4.0",
     "characters and creatures keep their detailed model this many times further out, 1 (original PS2 distances) .. 8; "
     "above 1 a simplified model that changes a character's look is never used (PAL only; env DRAKAN_LOD_DISTANCE)"},
    {"video", "draw_distance", "1.0",
     "people, creatures, plants and small objects are drawn this many times further out before they fade, 1 "
     "(original) .. 4; the level's view distance still limits it (PAL only; env DRAKAN_DRAW_DISTANCE)"},
    {"video", "draw_distance_taper", "1",
     "1 = draw_distance extends objects to at most 70000 units and large props whose own distance is already that "
     "far keep it (most of the cost of draw_distance); above 2 people stop at 70000 too; 0 = every object is drawn "
     "draw_distance times further out "
     "(PAL only; env DRAKAN_DRAW_DISTANCE_TAPER)"},
    {"video", "shadow_distance",
#if defined(__ANDROID__)
     "1",
#else
     "3",
#endif
     "the shadows under people and creatures fade out this many times further from the camera, 1 (original) .. 4; "
     "applied at the next level load (PAL only; env DRAKAN_SHADOW_DISTANCE)"},
    {"video", "model_lights", "4",
     "how many lights shine on one person, creature or object: 4 (original: the sun and the three nearest torches or "
     "spells) .. 16; above 4 the further lights are blended into those four instead of being left out (PAL only; env "
     "DRAKAN_MODEL_LIGHTS)"},
    {"video", "poly_near_clip", "1",
     "1 = clip the engine's projected polygons (ribbons, beams) against the camera near plane instead of drawing them "
     "whole; fixes starburst fans when the camera is inside an effect, 0 = original behaviour (PAL only; env "
     "DRAKAN_POLY_NEAR_CLIP)"},
    {"video", "camera_layer_fix", "1",
     "1 = a camera that swings behind the wall of a cellar or cave keeps showing the room Rynn is in instead of "
     "the outdoor world above it (which also froze her), 0 = original behaviour (PAL only; env "
     "DRAKAN_VIEW_LAYER_FIX)"},
    {"video", "wide_view_cells", "1",
     "1 = with a wide picture or a field of view above 80 the ground, buildings and scenery at the far left and right "
     "edges of the view are drawn (the world was cut to the 4:3 view at 80 degrees there), 0 = original behaviour "
     "(PAL only; env DRAKAN_WIDE_VIEW_CELLS)"},
    {"video", "hd_textures", "1",
     "1 = use replacement textures from texture_dir (also accepted: texture_replace) (env GSR_TEXREPLACE)"},
    {"video", "terrain_detail", "0",
     "1 = fine surface detail and large-scale variation on the ground and mountains, fixed in the world (Direct3D 11 "
     "renderer); 0 = the terrain exactly as before (env GSR_TERRAIN_DETAIL)"},
    {"video", "native_vertex_lighting", "1",
     "1 = the lighting of models with smooth shading is worked out by native code (the same colours, much less work "
     "for the game thread); 0 = by the game's own recompiled code; needs a restart (PAL only; env "
     "DRAKAN_NATIVE_VERTEX_LIGHTING)"},
    {"video", "draw_state_cache", "1",
     "1 = the Direct3D 11 renderer sets only the drawing state that changed since the previous draw (less work per "
     "draw, most with DLSS on ground made of many small pieces); 0 = every state set for every draw, as before. Same "
     "picture either way; needs a restart (env GSR_DRAW_STATE_CACHE)"},
    {"video", "terrain_batching", "0",
     "1 = ground passes that differ only in their texture are drawn together with one set of drawing state (less "
     "work per frame on ground made of many small pieces); 0 = every pass drawn on its own, as before. Same picture "
     "either way; needs a restart (env GSR_TERRAIN_BATCHING)"},
    {"video", "velocity_skip", "1",
     "1 = with DLSS on, ground and scenery that cannot move leave out their motion vector pass where nothing that "
     "moves was drawn under them yet (less work per frame); 0 = every draw writes its motion vectors, as before. DLSS "
     "reads the same motion either way; needs a restart (env GSR_VELOCITY_SKIP)"},
    {"video", "terrain_detail_strength", "1.00",
     "strength of the terrain detail, 0.25 .. 2 (env GSR_TERRAIN_STRENGTH)"},
    {"video", "terrain_distance", "1.0",
     "the ground keeps its textures this many times further out before the level's coarse far colour map takes over, "
     "1 (original) .. 4; about twice the terrain drawing work at 2 (PAL only; env DRAKAN_TERRAIN_DISTANCE)"},
    {"video", "view_distance", "1.0",
     "the world is drawn and its distance fog starts and ends this many times further out, 1 (original) .. 3; "
     "creatures, sounds and events keep their original distances; with far_scenery off some levels then show where "
     "their world ends (PAL only; env DRAKAN_VIEW_DISTANCE)"},
    {"video", "far_scenery", "1",
     "1 = with view_distance above 1 the world also draws the hills, islands and sea the level only shows from "
     "nearer places, so it does not end in a straight edge; in the Order of the Flame levels it also draws the "
     "hills and river banks visible from the camera out to the current fog horizon at view_distance 1; "
     "0 = only what the level lists for each place (PAL only, needs heap_extend; env DRAKAN_FAR_SCENERY)"},
    {"video", "terrain_cliffs", "0",
     "1 = steep mountain faces take their ground texture from the side instead of from above, so it is not stretched "
     "into streaks; patches of grass and rock on such faces then sit elsewhere than in the original picture "
     "(Direct3D 11 renderer); 0 = as before (env GSR_TERRAIN_CLIFFS)"},
    {"video", "ambient_occlusion", "off", "screen-space ambient occlusion: off | ssao | hbao"},
    {"video", "material_detail", "off",
     "relief shading inside HD textures from the material maps in texture_dir/materials (Direct3D 11 renderer): off = "
     "the picture exactly as before | hard = terrain, stone, wood, metal | all = also characters and foliage (env "
     "GSR_MATERIAL_DETAIL)"},
    {"video", "material_detail_strength", "1.00",
     "strength of the relief shading, 0.25 .. 2 (env GSR_MATERIAL_STRENGTH)"},
    {"video", "material_specular", "0.00",
     "highlight from the level's light on smooth materials, 0 .. 1; 0 = none (env GSR_MATERIAL_SPECULAR)"},
    {"video", "texture_dump", "0",
     "1 = write every decoded texture to <texture_dir>/dump/<hash>.png (for making replacements) (env GSR_TEXDUMP)"},
    {"video", "texture_dir", "textures", "texture pack / dump folder, relative to the exe folder (env GSR_TEXDIR)"},
    {"video", "hd_movies", "1",
     "1 = play the logo / intro / outro movies from the HD movie pack in the movies folder when it exists "
     "(analysis/scripts/fmv_hd_pack.py), 0 = the original 512x512 frames (env DRAKAN_HD_MOVIES)"},
    {"video", "texture_budget_mb", "0",
     "texture cache budget in MB, 0 = auto (40 % of the dedicated VRAM) (env GSR_TEXBUDGET)"},
    {"video", "game_texture_cache_kb", "auto",
     "the game's own texture memory: auto = 8192 KiB in Order of the Flame and in any level from a mod pack (their "
     "levels hold more textures; less and a level can wait for its textures; 16384 KiB there while far_scenery widens "
     "a view_distance above 1), the original 5530 KiB in the disc "
     "levels unless a view, draw, LOD or ground texture distance is above 1 (then the same raise; 16384 KiB with "
     "heap_extend) | native = always the original size | 1024 .. 16384 = that many KiB everywhere (PAL only; env "
     "DRAKAN_TEX_CACHE_KB)"},
    {"video", "hd_texture_keep_s", "60",
     "seconds an HD or upscaled texture stays in video memory after it was last drawn, 4 .. 600, so turning back "
     "shows it at once instead of the original texture until it is rebuilt; 0 = as before (dropped after 240 frames) "
     "(env GSR_TEXKEEP)"},
    {"video", "hd_texture_mips", "1",
     "1 = distant HD and upscaled textures are drawn from their smaller versions, as sharp as the screen can show, "
     "without the shimmer of an 8 times larger texture squeezed into one pixel; 0 = as before (env GSR_HDMIPS)"},

    {"subtitles", "narration", "1",
     "1 = subtitles for the intro / ending narration from subtitles/intro_<language>.srt, outro_<language>.srt; the "
     "game's own Options > Audio > Show Subtitles also switches them (env DRAKAN_SUBTITLES)"},
    {"subtitles", "size", "auto", "size of the narration subtitles: auto (by window height) or 0.5 .. 3.0"},
    {"subtitles", "dialogue_scale", "1.0", "size of in-game dialogue subtitles: 0.75 .. 1.40"},

    {"audio", "enabled", "1", "0 = no sound output (the SPU2 is still emulated silently) (env DRAKAN_AUDIO)"},
    {"audio", "volume", "100", "master volume in percent, 0..200 (env DRAKAN_VOLUME)"},
    {"audio", "voice_volume", "100", "dialogue volume in percent, 0..100"},
    {"audio", "effects_volume", "100", "sound effects volume in percent, 0..100"},
    {"audio", "device", "default",
     "default = follow the Windows default output device (also when it changes), or part of a device name, e.g. "
     "Speakers (env DRAKAN_AUDIO_DEVICE)"},
};

using drakan_text::lower;
using drakan_text::trim;

std::string readFile(const std::string& path, bool& ok) {
    ok = false;
    std::string data;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
            data.append(buf, n);
        std::fclose(f);
        ok = true;
    }
    return data;
}

// Parses ini text into `out` ("section.key" -> value).
void parseInto(const std::string& text, std::map<std::string, std::string>& out) {
    std::string section;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos)
            e = text.size();
        std::string line = trim(text.substr(pos, e - pos));
        pos = e + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#')
            continue;
        if (line[0] == '[') {
            const size_t r = line.find(']');
            section = lower(trim(line.substr(1, r == std::string::npos ? std::string::npos : r - 1)));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = lower(trim(line.substr(0, eq)));
        std::string v = line.substr(eq + 1);
        const size_t sc = v.find(" ;"); // trailing comment
        if (sc != std::string::npos)
            v = v.substr(0, sc);
        out[section + "." + k] = trim(v);
    }
}

// Offset just after the "[sec]" header line, or npos.
size_t sectionBodyStart(const std::string& text, const std::string& sec) {
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t e = text.find('\n', pos);
        const size_t next = e == std::string::npos ? text.size() : e + 1;
        const std::string line = trim(text.substr(pos, (e == std::string::npos ? text.size() : e) - pos));
        if (!line.empty() && line[0] == '[') {
            const size_t r = line.find(']');
            if (lower(trim(line.substr(1, r == std::string::npos ? std::string::npos : r - 1))) == sec)
                return next;
        }
        pos = next;
    }
    return std::string::npos;
}

// Appends the keys/sections of kEntries that are missing from `text`. Returns true when text changed.
bool complete(std::string& text, const std::string& nl) {
    std::map<std::string, std::string> have;
    parseInto(text, have);
    bool changed = false;
    if (text.empty()) {
        text = "; drakan.ini - Drakan port settings. Environment variables (named in the comments) override these "
               "values." +
               nl;
        changed = true;
    }
    std::vector<std::string> sections;
    for (const Entry& en : kEntries)
        if (std::find(sections.begin(), sections.end(), en.section) == sections.end())
            sections.push_back(en.section);
    for (const std::string& sec : sections) {
        std::string add;
        for (const Entry& en : kEntries) {
            if (sec != en.section || have.count(sec + "." + en.key))
                continue;
            if (en.comment && en.comment[0])
                add += "; " + std::string(en.comment) + nl;
            add += std::string(en.key) + " = " + en.def + nl;
        }
        if (add.empty())
            continue;
        changed = true;
        size_t at = sectionBodyStart(text, sec);
        if (at == std::string::npos) {
            if (!text.empty() && text.back() != '\n')
                text += nl;
            text += nl + "[" + sec + "]" + nl + add;
        } else {
            if (at == text.size() && (text.empty() || text.back() != '\n'))
                add = nl + add;
            text.insert(at, add);
        }
    }
    return changed;
}

// One-time changes of defaults that older builds wrote into the file. A file without settings_revision is from before
// revision 1; complete() adds the entry afterwards, so a value the player sets later is never touched again.
// Revision 1: vertex_processing cpu (the former default) becomes auto.
bool revise(std::string& text) {
    std::map<std::string, std::string> have;
    parseInto(text, have);
    const auto value = have.find("video.vertex_processing");
    if (have.count("general.settings_revision") || value == have.end() || lower(value->second) != "cpu")
        return false;
    bool changed = false;
    for (size_t pos = sectionBodyStart(text, "video"); pos < text.size();) {
        const size_t e = std::min(text.find('\n', pos), text.size());
        const std::string line = text.substr(pos, e - pos);
        if (trim(line).rfind('[', 0) == 0)
            break;
        const size_t eq = line.find('=');
        if (eq != std::string::npos && lower(trim(line.substr(0, eq))) == "vertex_processing") {
            const size_t at = lower(line).find("cpu", eq);
            if (at != std::string::npos) {
                text.replace(pos + at, 3, "auto");
                changed = true;
                pos = e + 2; // the line grew by one
                continue;
            }
        }
        pos = e + 1;
    }
    return changed;
}

const Entry* findEntry(const char* section, const char* key) {
    for (const Entry& e : kEntries)
        if (!std::strcmp(e.section, section) && !std::strcmp(e.key, key))
            return &e;
    return nullptr;
}

const std::map<std::string, std::string>& loadedValues() {
    const std::string& path = iniPath();
    if (path.empty()) {
        // Android's app directory arrives after the shared library's static initialization.
        static const std::map<std::string, std::string> defaults;
        return defaults;
    }
    static const auto values = [&path] {
        bool ok = false;
        std::string text = readFile(path, ok);
        const std::string nl = (!ok || text.find("\r\n") != std::string::npos) ? "\r\n" : "\n";
        const bool revised = revise(text);
        if (complete(text, nl) || revised) {
            if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
                std::fwrite(text.data(), 1, text.size(), f);
                std::fclose(f);
            }
        }
        std::map<std::string, std::string> parsed;
        parseInto(text, parsed);
        return parsed;
    }();
    return values;
}
} // namespace

const std::string& iniPath() {
#if defined(__ANDROID__)
    if (!std::getenv("DRAKAN_ANDROID_DATA_DIR")) {
        static const std::string unavailable;
        return unavailable;
    }
#endif
    static std::string p = [] {
        if (const char* e = std::getenv("DRAKAN_INI"))
            if (*e)
                return std::string(e);
        return exeDir() + "drakan.ini";
    }();
    return p;
}

void load() {
    loadedValues();
}

std::string getString(const char* section, const char* key, const char* env, const char* def) {
    const auto& values = loadedValues();
    if (env && *env)
        if (const char* e = std::getenv(env))
            if (*e)
                return e;
    auto it = values.find(lower(section) + "." + lower(key));
    if (it != values.end())
        return it->second;
    if (!def)
        if (const Entry* en = findEntry(section, key))
            def = en->def;
    return def ? def : "";
}

int getInt(const char* section, const char* key, const char* env, int def) {
    const std::string s = getString(section, key, env, nullptr);
    if (s.empty() || lower(s) == "auto")
        return def;
    return std::atoi(s.c_str());
}

double getFloat(const char* section, const char* key, const char* env, double def) {
    const std::string s = getString(section, key, env, nullptr);
    if (s.empty() || lower(s) == "auto")
        return def;
    return std::atof(s.c_str());
}

bool getBool(const char* section, const char* key, const char* env, bool def) {
    const std::string s = lower(getString(section, key, env, nullptr));
    if (s.empty() || s == "auto")
        return def;
    return !(s == "0" || s == "false" || s == "no" || s == "off");
}

bool deepLoggingEnabled() {
    static const bool enabled = getBool("general", "deep_logging", nullptr, false);
    return enabled;
}

const char* diagnosticValue(const char* env, const char* deepDefault) {
    if (const char* value = std::getenv(env))
        return value;
    return deepLoggingEnabled() ? deepDefault : nullptr;
}

static std::atomic<bool> g_keyboardPrompts{false};
void setKeyboardPrompts(bool keyboard) {
    g_keyboardPrompts = keyboard;
}
bool keyboardPrompts() {
    return g_keyboardPrompts;
}

bool isSet(const char* section, const char* key, const char* env) {
    const std::string s = lower(getString(section, key, env, nullptr));
    return !s.empty() && s != "auto";
}
} // namespace drakan_cfg
