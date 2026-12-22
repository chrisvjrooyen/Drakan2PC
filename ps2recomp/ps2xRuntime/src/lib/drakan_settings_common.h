// Drakan: the platform-free half of the PC Settings host, shared by the Windows D3D11 host (drakan_settings_host.cpp)
// and the portable raylib host (drakan_portable_ui.cpp). Backends override capabilities() / applyVideo() for their
// renderer and call applyCommonVideo() for the settings that do not depend on it.
#pragma once
#include "drakan_config.h"
#include "drakan_audio_mix.h"
#include "drakan_debug_menu.h"
#include "drakan_issue.h"
#include "drakan_dual_wield.h"
#include "drakan_polyclip.h"
#include "drakan_region.h"
#include "drakan_save_guard.h"
#include "drakan_foliage.h"
#include "drakan_model_detail.h"
#include "drakan_terrain_distance.h"
#include "drakan_view_distance.h"
#include "drakan_vertex_path.h"
#include "drakan_fpsmeter.h"
#include "drakan_subtitles.h"
#include "drakan_tab_screen.h"
#include "drakan_widescreen.h"
#include "gameui/UiSkin.h"
#include "input/DrakanInput.h"
#include "settings/Host.h"
#include "settings/Hud.h"
#include "spu2/AudioOutput.h"

#if defined(PS2X_HAVE_GSR)
#include "drakan_scene_camera.h"
#endif

#include <algorithm>
#include <atomic>

namespace drakan_settings_host {

class CommonSettingsHost : public dsettings::ISettingsHost {
public:
    explicit CommonSettingsHost(std::atomic<spu2::AudioOutput*>& audio) : audio_(audio) {}

    static bool issueReportingVisible() { return drakan_issue::available() && issueReportingSetting().load(); }
    bool canReportIssue() const override { return issueReportingVisible(); }
    void reportIssue() override { drakan_issue::report("PC Options"); }

    // Capabilities every host provides; a backend adds its renderer's features.
    static dsettings::HostCaps commonCapabilities() {
        dsettings::HostCaps c;
        c.hdTextures = true;
        c.foliageWind = drakan_foliage::available();
        c.modelDetail = drakan_model_detail::available();
        c.vertexProcessingGpu = drakan_vertex_path::gpuAvailable();
        if (c.vertexProcessingGpu)
            c.vertexProcessingStatus =
                std::string("In use now: ") +
                (std::string(drakan_vertex_path::activePath()) == "cpu" ? "the processor." : "the graphics card.");
        c.terrainDistance = drakan_terrain_distance::available();
        c.viewDistance = drakan_view_distance::available();
        c.polyNearClip = drakan_polyclip::available();
        using drakan_region::Feature;
        using drakan_region::supports;
        c.promptStyle = supports(Feature::UiPrompts);
        if (!supports(Feature::AudioMix))
            c.unavailableSettings.insert({"audio.voice_volume", "audio.effects_volume"});
        c.directMouseLook = supports(Feature::DirectMouseLook);
        auto require = [&](Feature feature, std::initializer_list<const char*> keys) {
            if (!supports(feature))
                c.unavailableSettings.insert(keys.begin(), keys.end());
        };
        require(Feature::DirectMouseLook,
                {"input.mouse.free_combat", "input.mouse.camera_follow", "input.mouse.pitch_persist",
                 "input.mouse.dragon_mode", "input.mouse.dragon_sensitivity", "input.mouse.dragon_smoothing",
                 "input.mouse.dragon_camera_carry"});
        require(Feature::MovementInput, {"input.keyboard.strafe", "input.keyboard.dragon_strafe"});
        require(Feature::BowAim, {"input.mouse.bow_aim"});
        if (!supports(Feature::InventoryGridMouse) && !supports(Feature::MapMouse))
            c.unavailableSettings.insert("input.menu.inventory_mouse");
        require(Feature::MovieSkip, {"general.skip_intro_videos"});
        if (!supports(Feature::QuickSlots))
            c.unavailableBindingActions.insert(
                {"QUICK1", "QUICK2", "QUICK3", "QUICK4", "QUICK5", "QUICK6", "QUICK7", "QUICK8", "QUICK9"});
        if (!supports(Feature::DirectCommands))
            c.unavailableBindingActions.insert({"ACT:0x114", "ACT:0x115", "ACT:0x0e", "ACT:0x17"});
        if (!supports(Feature::SavePages))
            c.unavailableBindingActions.insert({"QUICKSAVE", "QUICKLOAD"});
        require(Feature::Widescreen, {"video.aspect", "video.hud_scale", "video.fov", "video.hud_aspect_correct",
                                      "video.smooth_menu_highlight"});
        require(Feature::FrameRate, {"video.world_rate"});
        require(Feature::InventoryViews, {"general.inventory_screen"});
        require(Feature::ModernTitle, {"general.title_menu"});
        require(Feature::ModernSave, {"general.save_menu"});
        require(Feature::ModernPause, {"general.pause_menu"});
        require(Feature::DualWield, {"general.dual_wield"});
        require(Feature::DebugMenu, {"general.debug_menu", "general.ootf_debug_gold"});
#if defined(PS2X_HAVE_DRAKAN_INPUT)
        if (!supports(Feature::AdvancedInput) && !supports(Feature::BasicInput))
            c.unavailableSettings.insert("general.skip_memcard_warning");
#else
        require(Feature::AdvancedInput, {"general.skip_memcard_warning"});
        c.unavailableSettings.insert("general.debug_menu"); // drives the input glue's PadMgr hook
        c.unavailableSettings.insert("general.ootf_debug_gold");
#endif
        if (c.unavailableSettings.contains("general.debug_menu")) {
            c.unavailableBindingActions.insert("DEBUG_MENU");
            c.unavailableSettings.insert("input.gamepad.debug_menu_combo");
        }
        require(Feature::NarrationSubtitles, {"subtitles.narration", "subtitles.size"});
#if defined(PS2X_HAVE_GSR)
        require(Feature::DialoguePresentation, {"subtitles.dialogue_scale"});
        require(Feature::SceneCamera, {"video.ambient_occlusion"});
#else
        c.unavailableSettings.insert({"subtitles.dialogue_scale", "video.ambient_occlusion"});
#endif
        require(Feature::SceneHooks,
                {"video.upscaler", "video.dlss", "video.dlss_neural", "video.dlss_neural_resolution",
                 "video.dlss_neural_style", "video.dlss_neural_strength", "video.dlss_neural_keep_colors",
                 "video.dlss_preset", "video.dlss_sharpness", "video.ray_shadows", "video.ray_gi",
                 "video.ray_reflections", "video.modern_water", "video.frame_generation", "video.frame_generator",
                 "video.reflex"});
        c.restartKeys = {"video.world_rate", "general.language", "general.cpu_affinity", "general.ui_prompts"};
        return c;
    }

    dsettings::ApplyResult applyAudio(const dsettings::AudioSettings& n, const dsettings::AudioSettings& p) override {
        drakan_audio_mix::setVolumes(n.voiceVolume, n.effectsVolume);
        if (spu2::AudioOutput* a = audio_.load()) {
            a->setMuted(!n.enabled);
            a->setMasterGain(std::max(0, n.volume) / 100.0f);
            if (n.device != p.device && capabilities().audioDeviceSelect)
                a->setOutputDevice(n.device.empty() ? "default" : n.device);
        }
        return {};
    }

    std::vector<std::string> audioDevices() const override {
        std::vector<std::string> v;
        for (const auto& d : spu2::AudioOutput::enumerateDevices())
            v.push_back(d.name);
        return v;
    }

    dsettings::ApplyResult applySubtitles(const dsettings::SubtitleSettings& n,
                                          const dsettings::SubtitleSettings&) override {
        drakan_subtitles::setEnabled(n.narration);
        drakan_subtitles::setSize(n.size);
#if defined(PS2X_HAVE_GSR)
        drakan_scene_camera::setDialogueScale(n.dialogueScale);
#endif
        return {};
    }

    dsettings::ApplyResult applyGeneral(const dsettings::GeneralSettings& n,
                                        const dsettings::GeneralSettings& p) override {
        dsettings::setActivePromptStyle(n.prompts); // the menus follow at once; the game's own text after a restart
        gameui::setModernTextScale(n.modernTextScale);
        dsettings::setActiveUiFont(dsettings::uiFontFromName(n.uiFont));
        drakan_tab::setEnabled(n.inventoryScreen == dsettings::InventoryScreen::Modern);
        if (n.pauseMenu != p.pauseMenu) // applies from the next Esc (an open pause falls back to the native page)
            drakan_pause_screen::setEnabled(n.pauseMenu == dsettings::PauseMenu::Modern);
        // From the next opening of those screens; an open one falls back to its native page.
        if (n.saveMenu != p.saveMenu)
            drakan_menu_screens::setSaveModern(n.saveMenu == dsettings::SaveMenu::Modern);
#if !defined(__ANDROID__)
        if (n.titleMenu != p.titleMenu)
            drakan_menu_screens::chooseTitleModern(n.titleMenu == dsettings::TitleMenu::Modern);
#endif
        issueReportingSetting().store(n.showIssueReporting);
        drakan_dual_wield::setEnabled(n.dualWield);
#if defined(PS2X_HAVE_DRAKAN_INPUT)
        drakan_debug_menu::setEnabled(n.debugMenu);
        if (n.ootfDebugGold != p.ootfDebugGold)
            drakan_debug_menu::setOotfGoldEnabled(n.ootfDebugGold);
#endif
        return {};
    }

    std::string defaultInputIni() const override { return drakan_input::Config::defaultIniText(); }

protected:
    // Video settings that do not depend on the renderer.
    static void applyCommonVideo(const dsettings::VideoSettings& n, const dsettings::VideoSettings& p) {
        if (n.showFps != p.showFps)
            drakan_fpsmeter::setMode(n.showFps);
        if (n.fpsPosition != p.fpsPosition)
            drakan_fpsmeter::setCornerText(n.fpsPosition.c_str());
        if (n.fieldOfView != p.fieldOfView)
            drakan_ws::setFieldOfView(n.fieldOfView);
        if (n.polyNearClip != p.polyNearClip)
            drakan_polyclip::configure(n.polyNearClip);
        if (n.foliageWind != p.foliageWind || n.foliageWindStrength != p.foliageWindStrength)
            drakan_foliage::configure(drakan_foliage::modeFromText(n.foliageWind.c_str()), n.foliageWindStrength);
        if (n.lodDistance != p.lodDistance || n.drawDistance != p.drawDistance)
            drakan_model_detail::configure(n.lodDistance, n.drawDistance);
        if (n.drawDistanceTaper != p.drawDistanceTaper)
            drakan_model_detail::configureTaper(n.drawDistanceTaper);
        if (n.vertexProcessing != p.vertexProcessing)
            drakan_vertex_path::configure(n.vertexProcessing);
        if (n.terrainDistance != p.terrainDistance)
            drakan_terrain_distance::configure(n.terrainDistance);
        if (n.viewDistance != p.viewDistance)
            drakan_view_distance::configure(n.viewDistance);
        if (n.farScenery != p.farScenery)
            drakan_view_distance::configureScenery(n.farScenery);
    }

private:
    static std::atomic<bool>& issueReportingSetting() {
        static std::atomic<bool> enabled{drakan_cfg::getBool("general", "show_issue_reporting", nullptr, true)};
        return enabled;
    }

    std::atomic<spu2::AudioOutput*>& audio_;
};

// The HUD layers that only read shared game state: the FPS counter and the modern bow aim crosshair (the camera's
// centre ray, so the centre of the game image). Subtitles register through drakan_subtitles::installHudLayer().
inline void installSharedHudLayers() {
    dsettings::HudLayer stats;
    stats.active = [] { return drakan_fpsmeter::mode() > 0; };
    stats.draw = [](const dsettings::HudView& view) {
        dsettings::drawStatsPanel(drakan_fpsmeter::lines(), drakan_fpsmeter::corner(), view.w, view.h, view.uiScale);
    };
    dsettings::hudLayers().set(dsettings::HudSlot::Stats, std::move(stats));
    dsettings::HudLayer crosshair;
    crosshair.active = [] {
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
        if (drakan_debug_menu::crosshairVisible())
            return true;
#endif
        return drakan_input::module().bowCrosshairVisible();
    };
    crosshair.draw = [](const dsettings::HudView& view) {
        dsettings::drawCrosshair(view.imageX() + view.imageW() * 0.5f, view.imageY() + view.imageH() * 0.5f,
                                 view.uiScale);
    };
    dsettings::hudLayers().set(dsettings::HudSlot::Crosshair, std::move(crosshair));
    drakan_save_guard::installHudLayer(); // a refused quick load says why
}

} // namespace drakan_settings_host
