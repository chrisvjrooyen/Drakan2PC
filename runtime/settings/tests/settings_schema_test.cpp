// The settings schema (settings/Schema.h) both settings UIs draw, and ModernSettings, the modern pages' apply path.
// In-memory files and a fake host; no window, GPU or ImGui.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>

#include "gameui/UnifiedOptions.h"
#include "input/ControllerIcons.h"
#include "settings/Bindings.h"
#include "settings/ModernSettings.h"
#include "settings/Schema.h"
#include "settings/Store.h"

using namespace dsettings;

static int checks = 0, failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            std::printf("FAIL %d: %s\n", __LINE__, #c);                                                                \
        }                                                                                                              \
    } while (0)

namespace {

struct Host final : ISettingsHost {
    int video = 0, audio = 0, general = 0, reloads = 0, restarts = 0;
    VideoSettings lastVideo;
    AudioSettings lastAudio;
    std::vector<std::string> restartReasons;
    HostCaps caps;
    Host() {
        caps.frameLimiter = caps.anisotropic = caps.mipBias = caps.textureUpscale = true;
        caps.hdTextures = caps.textureDump = caps.languageSelect = caps.promptStyle = true;
        caps.textureUpscaleFilters = {"default", "xbrz"};
        caps.dlss = caps.dlssNeural = caps.modernWater = caps.exclusiveFullscreen = caps.rendererChoice = true;
        caps.frameGenerationDlss = true;
        caps.restartKeys = {"video.world_rate", "general.language", "general.ui_prompts"};
    }
    HostCaps capabilities() const override { return caps; }
    MonitorInfo monitor() const override {
        MonitorInfo m;
        m.nativeWidth = 2560;
        m.nativeHeight = 1440;
        m.modes = {{1920, 1080, 60}, {2560, 1440, 144}};
        return m;
    }
    std::vector<std::string> audioDevices() const override { return {"Speakers", "Headphones"}; }
    ApplyResult applyVideo(const VideoSettings& n, const VideoSettings&) override {
        ++video;
        lastVideo = n;
        return {};
    }
    ApplyResult applyAudio(const AudioSettings& n, const AudioSettings&) override {
        ++audio;
        lastAudio = n;
        return {};
    }
    ApplyResult applyGeneral(const GeneralSettings&, const GeneralSettings&) override {
        ++general;
        return {};
    }
    void reloadBindings(const std::string&) override { ++reloads; }
    void requestRestart(const std::vector<std::string>& r) override {
        ++restarts;
        restartReasons = r;
    }
};

struct Files {
    std::string drakan, input;
    int writes = 0;
    FileIO io() {
        FileIO f;
        f.read = [this](const std::string& path, std::string& out) {
            out = path == "drakan.ini" ? drakan : input;
            return true;
        };
        f.write = [this](const std::string& path, const std::string& text) {
            ++writes;
            (path == "drakan.ini" ? drakan : input) = text;
            return true;
        };
        return f;
    }
};

std::vector<const gameui::SettingRow*> allRows(const gameui::SettingsSchema& sc) {
    std::vector<const gameui::SettingRow*> v;
    for (const auto& p : sc.pages)
        for (const auto& s : p.sections)
            for (const auto& r : s.rows)
                v.push_back(&r);
    return v;
}

SchemaEnv env(const Host& h, bool link = true) {
    SchemaEnv e;
    e.caps = h.capabilities();
    e.monitor = h.monitor();
    e.audioDevices = h.audioDevices();
    e.linkSensitivity = link;
    return e;
}

void testCoverage() {
    Host h;
    const Settings s;
    const gameui::SettingsSchema sc = buildSettingsSchema(s, env(h));
    CHECK(sc.pages.size() == 4 && sc.pages[0].id == "display" && sc.pages[3].id == "gameplay");
    std::set<std::string> keys;
    for (const auto* r : allRows(sc)) {
        CHECK(!r->key.empty() && !r->label.empty());
        CHECK(keys.insert(r->key).second); // unique
        if (r->kind != gameui::SettingKind::Info)
            CHECK(!r->help.empty());
    }
    // Every setting of the field table has a row (the window size keys are the size presets row and the overlay's
    // free size field; `fullscreen` is written together with window_mode). This is what makes a new setting show up
    // in the F1 overlay and the modern pages: add its row to Schema.cpp.
    for (const std::string& k : settingKeys()) {
        if (k == "video.fullscreen" || k == "video.window_width" || k == "video.window_height")
            continue;
        if (!keys.count(k))
            std::printf("  no schema row for %s\n", k.c_str());
        CHECK(keys.count(k) == 1);
    }
    CHECK(keys.count(kKeyWindowSize) && keys.count(kKeyWindowCustom) && keys.count(kKeyLinkSensitivity));
    CHECK(keys.count("general.dual_wield"));
    // Bow combat: a Gameplay choice, Order of the Flame by default, the original PS2 bow or modern.
    {
        const auto* bow = sc.find("input.mouse.bow_aim");
        CHECK(bow && bow->kind == gameui::SettingKind::Choice && bow->choices.size() == 3);
        CHECK(bow && bow->current == 0 && bow->choices[0].value == "ootf" && bow->choices[1].value == "native");
        bool onGameplay = false;
        for (const auto& sec : sc.pages[3].sections)
            for (const auto& row : sec.rows)
                onGameplay |= row.key == "input.mouse.bow_aim";
        CHECK(onGameplay);
    }
    CHECK(keys.count("general.debug_menu"));
    CHECK(keys.count("input.gamepad.debug_menu_combo"));
    CHECK(keys.count("input.keyboard.directional_attack"));
    // Scopes: the overlay's own size and free size field are overlay only; the link switch is modern only.
    CHECK(sc.find("general.settings_ui_scale")->scope == gameui::SettingScope::OverlayOnly);
    CHECK(sc.find("general.modern_text_scale"));
    CHECK(sc.find("subtitles.dialogue_scale"));
    CHECK(sc.find(kKeyWindowCustom)->scope == gameui::SettingScope::OverlayOnly);
    CHECK(sc.find(kKeyLinkSensitivity)->scope == gameui::SettingScope::ModernOnly);
    // Restart marks and risky rows.
    CHECK(sc.find("video.world_rate")->restart && sc.find("general.language")->restart);
    // CPU cores: a restart-time choice with automatic first; a hex mask from drakan.ini shows as a custom value.
    {
        const auto* row = sc.find("general.cpu_affinity");
        CHECK(row && row->restart && row->kind == gameui::SettingKind::Choice);
        CHECK(row->choices.size() >= 2 && row->choices[0].value == "auto" && row->current == 0);
        SettingsStore custom;
        custom.loadFromText("[general]\ncpu_affinity = 0xFFF\n", "");
        const auto csc = buildSettingsSchema(custom.loaded(), env(h));
        const auto* crow = csc.find("general.cpu_affinity");
        CHECK(crow && crow->current == -1 && crow->currentLabel == "Custom (0xfff)");
    }
    CHECK(sc.find("video.window_mode")->confirm && sc.find(kKeyWindowSize)->confirm && sc.find("video.scale")->confirm);
    CHECK(!sc.find("video.vsync")->confirm);
    // Bindings: both layers, every action of the catalogue, conflicts listed.
    CHECK(sc.bindings.size() == 2 && sc.bindings[0].id == "game" && sc.bindings[1].id == "menu");
    size_t n = 0;
    for (const auto& g : sc.bindings[0].groups)
        n += g.actions.size();
    CHECK(n == gameActions().size());
}

// Brightness and contrast are live sliders on the Display page (players could only set them in drakan.ini before),
// greyed out without a renderer that applies them; drakan.ini values outside 0.5 .. 1.5 are clamped.
void testPictureTone() {
    Host h;
    Settings s;
    {
        const gameui::SettingsSchema sc = buildSettingsSchema(s, env(h));
        for (const char* key : {"video.brightness", "video.contrast"}) {
            const auto* r = sc.find(key);
            CHECK(r && r->kind == gameui::SettingKind::Slider && !r->restart && !r->enabled);
            CHECK(r && r->min == 0.5f && r->max == 1.5f && r->value == 1.0f);
        }
        bool onDisplay = false;
        for (const auto& sec : sc.pages[0].sections)
            for (const auto& row : sec.rows)
                onDisplay |= row.key == "video.brightness";
        CHECK(onDisplay);
    }
    h.caps.pictureTone = true;
    bool link = true;
    CHECK(applySettingChange(s, link, "video.brightness", "1.35"));
    CHECK(applySettingChange(s, link, "video.contrast", "0.8"));
    const gameui::SettingsSchema live = buildSettingsSchema(s, env(h));
    CHECK(live.find("video.brightness")->enabled && std::fabs(live.find("video.brightness")->value - 1.35f) < 1e-5f);
    CHECK(std::fabs(live.find("video.contrast")->value - 0.8f) < 1e-5f);
    SettingsStore clamped;
    clamped.loadFromText("[video]\nbrightness = 4\ncontrast = 0.1\n", "");
    CHECK(clamped.loaded().video.brightness == 1.5f && clamped.loaded().video.contrast == 0.5f);
}

void testRoundTrip() {
    Host h;
    Settings s;
    bool link = true;
    const gameui::SettingsSchema sc = buildSettingsSchema(s, env(h));
    for (const auto* r0 : allRows(sc)) {
        const std::string key = r0->key;
        std::vector<std::string> values;
        if (r0->kind == gameui::SettingKind::Toggle)
            values = {r0->onValue, r0->offValue};
        else if (r0->kind == gameui::SettingKind::Choice)
            for (const auto& c : r0->choices)
                values.push_back(c.value);
        for (const std::string& v : values) {
            Settings t = s;
            CHECK(applySettingChange(t, link, key, v));
            const gameui::SettingsSchema sc2 = buildSettingsSchema(t, env(h, link));
            const gameui::SettingRow* r = sc2.find(key);
            if (!r || r->kind == gameui::SettingKind::Info)
                continue; // the row may move (window size in fullscreen)
            if (r->currentValue != v)
                std::printf("  %s: set %s, reads %s\n", key.c_str(), v.c_str(), r->currentValue.c_str());
            CHECK(r->currentValue == v);
            if (r->kind == gameui::SettingKind::Choice && key != kKeyWindowSize)
                CHECK(r->current >= 0 && r->choices[static_cast<size_t>(r->current)].value == v);
            if (r->kind == gameui::SettingKind::Toggle)
                CHECK(r->on == (v == r->onValue));
        }
    }
    // Sliders accept the numbers the pages send.
    Settings t;
    CHECK(applySettingChange(t, link, "video.fov", "95") && t.video.fieldOfView == 95.0f);
    CHECK(applySettingChange(t, link, "audio.volume", "150") && t.audio.volume == 150);
    CHECK(applySettingChange(t, link, kKeyWindowSize, "1600x900") && t.video.windowWidth == 1600 &&
          t.video.windowHeight == 900);
    CHECK(!applySettingChange(t, link, kKeyWindowSize, "big"));
    CHECK(!applySettingChange(t, link, "video.no_such_key", "1"));
    // Linked sensitivity: x drags y along; y alone unlinks.
    link = true;
    CHECK(applySettingChange(t, link, "input.mouse.sensitivity_x", "0.004") && t.controls.sensY == t.controls.sensX);
    CHECK(applySettingChange(t, link, "input.mouse.sensitivity_y", "0.003") && !link && t.controls.sensX > 0.0039f);
    CHECK(applySettingChange(t, link, kKeyLinkSensitivity, "1") && link && t.controls.sensY == t.controls.sensX);
    // Dependent rows say what they wait for.
    const gameui::SettingsSchema sc3 = buildSettingsSchema(Settings{}, env(h));
    CHECK(!sc3.find("video.dlss_preset")->enabled && !sc3.find("video.dlss_preset")->needs.empty());
    { // Frame generation: only with a renderer that has it; the generator and Reflex rows follow it.
        auto host = env(h);
        Settings owner;
        host.caps.frameGeneration = false;
        CHECK(!buildSettingsSchema(owner, host).find("video.frame_generation")->enabled);
        host.caps.frameGeneration = true;
        host.caps.frameGenerationStatus = "DLSS Frame Generation 2x";
        host.caps.frameGenerationDlss = true;
        auto sc = buildSettingsSchema(owner, host);
        CHECK(sc.find("video.frame_generation")->choices.size() == 4);
        CHECK(sc.find("video.frame_generation")->enabled && !sc.find("video.frame_generator")->enabled);
        CHECK(!sc.find("video.frame_generation_status"));
        owner.video.frameGeneration = "2x";
        sc = buildSettingsSchema(owner, host);
        CHECK(sc.find("video.frame_generator")->enabled && sc.find("video.reflex")->enabled);
        CHECK(sc.find("video.frame_generation_status")->text == "DLSS Frame Generation 2x");
        owner.video.frameGenerator = "fsr";
        CHECK(!buildSettingsSchema(owner, host).find("video.reflex")->enabled);
        owner.video.frameGenerator = "auto";
        host.caps.frameGenerationDlss = false; // only FSR: 2x is all there is, and there is no generator to choose
        sc = buildSettingsSchema(owner, host);
        CHECK(sc.find("video.frame_generation")->choices.size() == 2 &&
              sc.find("video.frame_generation")->current == 1);
        CHECK(!sc.find("video.frame_generator") && !sc.find("video.reflex"));
        owner.video.frameGeneration = "4x"; // from an older drakan.ini: still shown, so it can be changed
        owner.video.frameGenerator = "dlss";
        sc = buildSettingsSchema(owner, host);
        CHECK(sc.find("video.frame_generation")->current == 3 && sc.find("video.frame_generator")->current == 1);
        owner.video.frameGeneration = "2x";
        owner.video.frameGenerator = "auto";
        host.caps.frameGeneration = false; // another renderer: the setting can still be turned off
        CHECK(buildSettingsSchema(owner, host).find("video.frame_generation")->enabled);
    }
    { // On a renderer without NVIDIA DLSS the DLSS setting is shown as what it does there: temporal anti-aliasing.
        auto shared = env(h);
        shared.caps.dlss = true;
        shared.caps.vendorUpscalers = false;
        Settings owner;
        owner.video.dlss = "quality";
        const auto sc = buildSettingsSchema(owner, shared);
        const auto* row = sc.find("video.dlss");
        CHECK(row && row->label == "Temporal anti-aliasing");
        CHECK(row->help.find("no upscaling") != std::string::npos);
        CHECK(row->help.find("Direct3D 11") != std::string::npos);
        CHECK(row->choices.size() == 2 && row->choices[0].value == "off" && row->choices[1].value == "quality");
        CHECK(row->currentValue == "quality"); // the Direct3D 11 mode is kept, not rewritten
        CHECK(!sc.find("video.dlss_preset")->enabled);
        CHECK(sc.find("video.dlss_preset")->needs.find("Direct3D 11") != std::string::npos);
        CHECK(!sc.find("video.dlss_sharpness")->enabled);
        // Neural rendering: rows only with the runtime; its options only while it is on.
        CHECK(sc.find("video.dlss_neural") && sc.find("video.dlss_neural_style"));
        CHECK(!sc.find("video.dlss_neural_style")->enabled && !sc.find("video.dlss_neural_strength")->enabled);
        owner.video.dlssNeural = true;
        CHECK(buildSettingsSchema(owner, shared).find("video.dlss_neural_style")->enabled);
        CHECK(buildSettingsSchema(owner, shared).find("video.dlss_neural_strength")->enabled);
        CHECK(buildSettingsSchema(owner, shared).find("video.dlss_neural_keep_colors")->enabled);
        owner.video.dlssNeural = false;
        shared.caps.dlssNeural = false;
        CHECK(!buildSettingsSchema(owner, shared).find("video.dlss_neural"));
        CHECK(!buildSettingsSchema(owner, shared).find("video.dlss_neural_strength"));
        shared.caps.dlssNeural = true;
        owner.video.dlss = "off";
        const auto off = buildSettingsSchema(owner, shared);
        CHECK(off.find("video.dlss")->choices.size() == 2 && off.find("video.dlss")->choices[1].value == "dlaa");
        // With NVIDIA DLSS the row is the DLSS one.
        CHECK(!sc.find("video.upscaler")->enabled); // nothing to choose there
        shared.caps.vendorUpscalers = true;
        shared.caps.upscalerDlss = shared.caps.upscalerFsr = true;
        shared.caps.upscalerInUse = "dlss";
        owner.video.dlss = "quality";
        const auto rtx = buildSettingsSchema(owner, shared);
        CHECK(rtx.find("video.dlss")->label == "DLSS SR (experimental)");
        CHECK(rtx.find("video.upscaler")->choices.size() == 3 && rtx.find("video.upscaler")->currentValue == "auto");
        CHECK(rtx.find("video.dlss_preset")->enabled);
        // An AMD or Intel GPU: FSR under its own name, the same mode values, no NVIDIA choice and no DLSS model.
        shared.caps.upscalerDlss = false;
        shared.caps.upscalerInUse = "fsr";
        const auto amd = buildSettingsSchema(owner, shared);
        const auto* mode = amd.find("video.dlss");
        CHECK(mode->label == "FSR (experimental)" && mode->enabled && mode->choices.size() == 5);
        CHECK(mode->choices[1].value == "dlaa" && mode->choices[1].label == "Native AA");
        CHECK(mode->currentValue == "quality" && mode->help.find("NVIDIA") == std::string::npos);
        const auto* vendor = amd.find("video.upscaler");
        CHECK(vendor->enabled && vendor->choices.size() == 2 && vendor->choices[1].value == "fsr");
        CHECK(!amd.find("video.dlss_preset")->enabled);
        CHECK(amd.find("video.dlss_sharpness")->enabled && amd.find("video.dlss_sharpness")->label == "FSR sharpness");
        // A stored choice that this PC can not run stays visible and is not replaced.
        owner.video.upscaler = "dlss";
        shared.caps.dlss = false;
        shared.caps.upscalerInUse.clear();
        shared.caps.dlssStatus = "DLSS unavailable: not an NVIDIA GPU";
        const auto refused = buildSettingsSchema(owner, shared);
        CHECK(refused.find("video.upscaler")->currentValue == "dlss" && refused.find("video.upscaler")->enabled);
        CHECK(refused.find("video.upscaler")->choices.size() == 3);
        CHECK(refused.find("video.dlss")->help.find("not an NVIDIA GPU") != std::string::npos);
    }
    auto unavailable = env(h);
    unavailable.caps.modernWater = false;
    const auto unsupported = buildSettingsSchema(Settings{}, unavailable);
    CHECK(!unsupported.find("video.ray_reflections")->enabled);
    CHECK(!unsupported.find("video.ray_gi")->enabled);
    auto capable = env(h);
    capable.caps.modernWater = true;
    const auto independent = buildSettingsSchema(Settings{}, capable);
    CHECK(independent.find("video.ray_reflections")->enabled); // no modern-water prerequisite
    CHECK(independent.find("video.ray_reflections")->needs.empty());
    CHECK(independent.find("video.ray_gi")->enabled);
    CHECK(applySettingChange(t, link, "video.ray_gi", "1") && t.video.rayGlobalIllumination);

    auto touch = env(h);
    touch.caps.touchControls = true;
    const auto mobile = buildSettingsSchema(Settings{}, touch);
    CHECK(mobile.bindings.empty());
    CHECK(!mobile.find("video.window_mode"));
    CHECK(!mobile.find("general.ui_prompts"));
    CHECK(!mobile.find("input.mouse.sensitivity_x"));
    CHECK(!mobile.find("input.gamepad.deadzone"));
    CHECK(!mobile.find("input.gamepad.quick_bar_stick"));
    CHECK(!mobile.find("pad_layout.CROSS"));
    CHECK(!mobile.find("general.title_menu"));
    CHECK(mobile.find("video.aspect"));
    CHECK(mobile.find("input.gamepad.enabled"));
    CHECK(mobile.find("input.gamepad.layout"));
    gameui::SettingsSchema mobileOptions;
    gameui::foldGameOptions(mobile, {}, mobileOptions);
    CHECK(!mobileOptions.find(gameui::gameOptionKey(gameui::PauseOption::Vibration)));
    CHECK(mobileOptions.find(gameui::gameOptionKey(gameui::PauseOption::ReversePitch)));
}

void testModernApply() {
    Files f;
    f.drakan = "[video]\nvsync = 1\n";
    SettingsStore store({}, f.io());
    store.load();
    Host h;
    ModernSettings ms(h, store);
    ms.open();
    CHECK(ms.schema().find("video.vsync")->on);
    auto change = [&](const char* k, const char* v, bool final = true) {
        gameui::SettingsAction a;
        a.key = k;
        a.value = v;
        a.final = final;
        return ms.apply(a);
    };
    // A live setting: applied through the host and saved, nothing else.
    gameui::SettingsFeedback fb = change("video.vsync", "0");
    CHECK(fb.ok && fb.restartReasons.empty());
    CHECK(h.video == 1 && !h.lastVideo.vsync);
    CHECK(f.drakan.find("vsync = 0") != std::string::npos);
    CHECK(!ms.schema().find("video.vsync")->on);
    // A restart setting: saved, never sent live, the restart card's reason.
    fb = change("video.world_rate", "60");
    CHECK(fb.restartReasons == std::vector<std::string>{"World frame rate"});
    CHECK(h.video == 1); // world rate alone: no live video apply
    CHECK(f.drakan.find("world_rate = 60") != std::string::npos);
    // A slider drag: live while held, saved once on release.
    const int writes = f.writes;
    change("audio.volume", "150", false);
    change("audio.volume", "160", false);
    CHECK(h.audio == 2 && h.lastAudio.volume == 160 && f.writes == writes);
    change("audio.volume", "160", true);
    CHECK(f.writes == writes + 1 && f.drakan.find("volume = 160") != std::string::npos);
    // A revert (the keep card) goes through the same path.
    change("video.window_mode", "borderless");
    CHECK(h.lastVideo.windowMode == WindowMode::Borderless);
    gameui::SettingsAction rv;
    rv.key = "video.window_mode";
    rv.value = "windowed";
    rv.revert = true;
    ms.apply(rv);
    CHECK(h.lastVideo.windowMode == WindowMode::Windowed &&
          f.drakan.find("window_mode = windowed") != std::string::npos);
    // Bindings: bind, clear, reset; drakan_input.ini written and reloaded.
    gameui::SettingsAction b;
    b.kind = gameui::SettingsActionKind::Bind;
    b.layer = "game";
    b.action = "TRIANGLE";
    b.slot = 1;
    b.source = "Q";
    ms.apply(b);
    CHECK(h.reloads == 1);
    CHECK(std::find(ms.applied().controls.game.sourcesFor("TRIANGLE").begin(),
                    ms.applied().controls.game.sourcesFor("TRIANGLE").end(),
                    "Q") != ms.applied().controls.game.sourcesFor("TRIANGLE").end());
    {
        // Saved: the store re-read drakan_input.ini.
        const auto src = store.loaded().controls.game.sourcesFor("TRIANGLE");
        CHECK(std::find(src.begin(), src.end(), "Q") != src.end() && f.input.find("[bindings]") != std::string::npos);
    }
    {
        const auto& acts = ms.schema().bindings[0];
        bool shown = false;
        for (const auto& g : acts.groups)
            for (const auto& a : g.actions)
                if (a.id == "TRIANGLE")
                    for (const auto& sl : a.slots)
                        shown = shown || sl.source == "Q";
        CHECK(shown);
    }
    gameui::SettingsAction rs;
    rs.kind = gameui::SettingsActionKind::ResetBindings;
    rs.layer = "game";
    ms.apply(rs);
    CHECK(ms.applied().controls.game == store.defaults().controls.game);
    // Page defaults.
    gameui::SettingsAction rp;
    rp.kind = gameui::SettingsActionKind::ResetPage;
    rp.page = "audio";
    ms.apply(rp);
    CHECK(ms.applied().audio.volume == 100 && f.drakan.find("volume = 100") != std::string::npos);
    // Restart now.
    gameui::SettingsAction rr;
    rr.kind = gameui::SettingsActionKind::Restart;
    rr.value = "World frame rate\nLanguage";
    ms.apply(rr);
    CHECK(h.restarts == 1 && h.restartReasons == (std::vector<std::string>{"World frame rate", "Language"}));
    // Problems.
    fb = change("video.no_such_key", "1");
    CHECK(!fb.ok && !fb.error.empty());
    // The schema revision moves with every apply.
    const uint32_t r0 = ms.schema().revision;
    change("video.vsync", "1");
    CHECK(ms.schema().revision > r0);
}

// The Controls page's controller layout (modern pages only): the current scheme's buttons on foot and on Arokh, and
// the port's gamepad extras that are on. ModernSettings rebuilds the schema when the game's scheme changes.
void testControllerLayout() {
    Host h;
    h.caps.gamepad = true;
    Settings s;
    setControllerScheme(0);
    gameui::SettingsSchema sc = buildSettingsSchema(s, env(h));
    const gameui::SettingRow* tri = sc.find("pad_layout.TRIANGLE");
    CHECK(tri && tri->kind == gameui::SettingKind::Info && tri->focusable);
    CHECK(tri && tri->scope == gameui::SettingScope::ModernOnly && tri->label == "Triangle");
    CHECK(tri && tri->text == "Jump   (Arokh: Climb)");
    CHECK(sc.find("pad_layout.L1") &&
          sc.find("pad_layout.L1")->text.find("Arokh: Previous breath") != std::string::npos);
    CHECK(sc.find("pad_layout.LSTICK") && sc.find("pad_layout.LSTICK")->text == "Turn / move");
    CHECK(sc.find("pad_layout.START") && sc.find("pad_layout.SELECT") && sc.find("pad_layout.R3"));
    CHECK(!sc.find("pad_layout.L3") && !sc.find("pad_layout.LSTICK_UP"));
    // The extras, with the scheme's own buttons: Attack is Square, Quick Inventory R1 in scheme A.
    CHECK(sc.find("pad_extra.stick_crouch"));
    const gameui::SettingRow* dir = sc.find("pad_extra.directional_attack");
    CHECK(dir && dir->label == "Hold L2 + Left stick + Square");
    const gameui::SettingRow* quick = sc.find("pad_extra.quick_bar_stick");
    CHECK(quick && quick->label == "Hold R1 + Right stick");
    // Scheme C: twin stick, Attack on R1, Quick Inventory on Square.
    setControllerScheme(2);
    sc = buildSettingsSchema(s, env(h));
    CHECK(sc.find("pad_layout.LSTICK")->text == "Move / strafe");
    CHECK(sc.find("pad_layout.TRIANGLE")->text.rfind("Call Arokh / Use", 0) == 0);
    CHECK(sc.find("pad_extra.directional_attack")->label == "Hold L2 + Left stick + R1");
    CHECK(sc.find("pad_extra.quick_bar_stick")->label == "Hold Square + Right stick");
    // Extras off: their lines go; no gamepad: no extras section at all.
    s.controls.padStickCrouch = s.controls.padQuickBarStick = false;
    s.controls.padDirectionalAttack = "off";
    sc = buildSettingsSchema(s, env(h));
    CHECK(!sc.find("pad_extra.stick_crouch") && !sc.find("pad_extra.directional_attack") &&
          !sc.find("pad_extra.quick_bar_stick"));
    CHECK(sc.find("pad_layout.TRIANGLE"));
    // ModernSettings follows a scheme change without an apply.
    Files f;
    SettingsStore store({}, f.io());
    store.load();
    ModernSettings ms(h, store);
    ms.open();
    setControllerScheme(0);
    const uint32_t r0 = ms.schema().revision;
    CHECK(ms.schema().find("pad_layout.TRIANGLE")->text.rfind("Jump", 0) == 0);
    setControllerScheme(1);
    CHECK(ms.schema().revision > r0);
    CHECK(ms.schema().find("pad_layout.TRIANGLE")->text.rfind("Call Arokh / Use", 0) == 0);
    setControllerScheme(0);
    // The buttons are named as on the controller in use, as soon as it is picked up.
    ms.schema();
    drakan_input::setActiveController({true, 0x045e, 0x0b12, "Xbox controller"});
    CHECK(ms.schema().find("pad_layout.TRIANGLE")->label == "Y" &&
          ms.schema().find("pad_layout.START")->label == "Menu");
    CHECK(ms.schema().find("pad_extra.directional_attack")->label == "Hold LT + Left stick + X");
    drakan_input::setActiveController({true, 0x054c, 0x0ce6, "DualSense"});
    CHECK(ms.schema().find("pad_layout.TRIANGLE")->label == "Triangle" &&
          ms.schema().find("pad_layout.START")->label == "Options");
    setActivePromptStyle(PromptStyle::Switch); // a chosen set wins over the pad
    CHECK(padButtonLabel("CROSS") == "B" && padButtonLabel("L2") == "ZL" && padButtonLabel("DPAD_UP") == "D-pad up");
    setActivePromptStyle(PromptStyle::Keyboard);
    drakan_input::setActiveController({});
    CHECK(padButtonLabel("CROSS") == "Cross");
    // The label rows are there always, and usable with Custom labels.
    Settings own;
    CHECK(!buildSettingsSchema(own, env(h)).find("input.gamepad.icon_bottom")->enabled);
    own.general.prompts = PromptStyle::Custom;
    own.controls.padIcons[0] = "Q:FF0000"; // typed in the ini
    const gameui::SettingsSchema custom = buildSettingsSchema(own, env(h));
    const gameui::SettingRow* bottom = custom.find("input.gamepad.icon_bottom");
    CHECK(bottom->enabled && bottom->current < 0 && bottom->currentLabel == "Q:FF0000");
}

} // namespace

int main() {
    {
        Host host;
        bool link = true;
        Settings settings;
        auto schema = buildSettingsSchema(settings, env(host));
        CHECK(schema.find("video.mip_bias")->currentValue == "auto");
        CHECK(schema.find("video.mip_bias")->currentLabel == "Auto");
        CHECK(applySettingChange(settings, link, "video.mip_bias", "0.00"));
        CHECK(!settings.video.mipBiasAuto && settings.video.mipBias == 0);
        CHECK(applySettingChange(settings, link, "video.mip_bias", "auto"));
        CHECK(settings.video.mipBiasAuto);
        CHECK(applySettingChange(settings, link, "video.mip_bias", "-0.37"));
        schema = buildSettingsSchema(settings, env(host));
        const auto* row = schema.find("video.mip_bias");
        CHECK(row->current >= 0 && row->choices[size_t(row->current)].value == "-0.37");
    }
    {
        Host host;
        host.caps.internalResolution = false;
        host.caps.directMouseLook = false;
        host.caps.unavailableBindingActions = {"QUICKSAVE", "QUICKLOAD"};
        host.caps.unavailableSettings = {"video.aspect"};
        auto schema = buildSettingsSchema(Settings{}, env(host));
        bool scale = false, aspect = false, audio = false, look = false;
        for (const auto* row : allRows(schema)) {
            if (row->key == "input.general.look_mode") {
                look = true;
                CHECK(!row->enabled && row->currentValue == "stick");
                CHECK(row->current == 1 && row->choices[1].label == "Right stick emulation");
            }
            if (row->key == "video.scale") {
                scale = true;
                CHECK(!row->enabled);
            }
            if (row->key == "video.aspect") {
                aspect = true;
                CHECK(!row->enabled);
            }
            if (row->key == "audio.volume") {
                audio = true;
                CHECK(row->enabled);
            }
        }
        CHECK(scale && aspect && audio && look);
        bool pauseBinding = false;
        for (const auto& layer : schema.bindings)
            for (const auto& group : layer.groups)
                for (const auto& action : group.actions) {
                    CHECK(action.id != "QUICKSAVE" && action.id != "QUICKLOAD");
                    pauseBinding = pauseBinding || action.id == "START";
                }
        CHECK(pauseBinding);
    }
    testCoverage();
    testPictureTone();
    testRoundTrip();
    testModernApply();
    testControllerLayout();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
