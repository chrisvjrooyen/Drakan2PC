// Drakan: the modern title menu (gameui TitleScreen, EE side drakan_menu_screens.inl), the Switch Campaigns button
// over the Original title menu, and the title backdrop picture of the chosen game.
#if defined(PS2X_HAVE_DRAKAN_SETTINGS)
#include "drakan_settings_host_internal.h"
#include "drakan_region.h"

#if defined(_WIN32)
#include "drakan_update.h"
#include "drakan_update_installer_win.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
#include "drakan_update_linux.h"
#endif

namespace drakan_settings_host::detail {

namespace {
struct TitleUi {
    gameui::TitleScreen screen;
    gameui::DrawList last;
    uint32_t session = 0, reactivated = 0;
    float fade = 0;
    double lastTime = -1;
    const gameui::UiSkin* skin = nullptr; // the skin the screen was built with (a campaign switch replaces it)
};
TitleUi g_titleUi;

bool g_modsNoticeDone = false; // it was shown and answered / closed (overlay thread)

// The update notice of the title's main page: the installer (Windows) or drakan_update_linux. True when an update
// is being installed and the game has been asked to close.
bool pollTitleUpdate(gameui::TitleState& st) {
#if defined(_WIN32)
    using drakan_update_installer::State;
    const State installer = drakan_update_installer::poll();
    if (installer == State::Launched) {
        drakan_win::requestClose();
        return true;
    }
    st.updateVersion = drakan_update::availableVersion();
    if (!st.updateVersion.empty() && drakan_update_installer::eligible()) {
        st.updateInstall = gameui::TitleUpdateInstall::Available;
        if (installer == State::Downloading)
            st.updateInstall = gameui::TitleUpdateInstall::Downloading;
        else if (installer == State::Failed)
            st.updateInstall = gameui::TitleUpdateInstall::Failed;
    }
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    using drakan_update_linux::Install;
    const auto notice = drakan_update_linux::poll();
    if (notice.install == Install::Ready) {
        drakan_win::requestClose();
        return true;
    }
    st.updateVersion = notice.version;
    if (notice.install == Install::Available)
        st.updateInstall = gameui::TitleUpdateInstall::Available;
    else if (notice.install == Install::Downloading)
        st.updateInstall = gameui::TitleUpdateInstall::Downloading;
    else if (notice.install == Install::Failed)
        st.updateInstall = gameui::TitleUpdateInstall::Failed;
#else
    (void)st;
#endif
    return false;
}

// A game's cover: previews/campaign-<id>.png (a mod pack's campaign, or a pack / the player replacing the
// cover of "d2" = The Ancients' Gates, "ootf" = Order of the Flame), else previews/game-<id>.png (the logo
// picture the player drops in for a built-in game). Nothing from the disc is stored in the repository.
void setGamePictures(gameui::TitleState& st, float viewW, float viewH) {
    for (gameui::TitleState::Game& g : st.games) {
        uint32_t pic = mapPreviewId("campaign-" + g.id);
        if (pic == 0)
            pic = mapPreviewId("game-" + g.id);
        if (pic != 0)
            g.cover = {gameui::ImageKind::LevelPreview, pic};
        // The classic game choice's full-screen background: previews/background-<id>.png (a pack's, or the player's
        // picture of "d2" / "ootf" next to the exe); none = plain black. The disc game shows the picture its title
        // menu shows, the texture pack's wide title art, and keeps background-d2.png (the 1280 x 720 cover, soft
        // on a large screen) for a pack without one or a file that does not decode.
        uint32_t bg = mapPreviewId("background-" + g.id);
        if (g.id == "d2") {
            const uint32_t art = titleArtPictureId(viewH > 0 ? viewW / viewH : 16.0f / 9);
            if (drakan_title_picture::choose(pictureLoad(art), pictureLoad(bg)) ==
                drakan_title_picture::Source::TitleArt)
                bg = art;
        }
        if (bg != 0)
            g.background = {gameui::ImageKind::LevelPreview, bg};
    }
}

// Why a joined session ended (host left / connection lost): shown on the main page for 12 s, dropped once
// the player opens the Multiplayer page (its Join screen carries the same text).
void setConnectionNote(gameui::TitleState& st, bool multiplayerPage, double now) {
    static double s_noticeSince = -1;
    const std::string& en = st.multiplayer.endNotice;
    if (!en.empty() && multiplayerPage) {
        drakan_netplay::dismissNotice();
        s_noticeSince = -1;
    } else if (!en.empty()) {
        if (s_noticeSince < 0)
            s_noticeSince = now;
        if (now - s_noticeSince > 12.0) {
            drakan_netplay::dismissNotice();
            s_noticeSince = -1;
        } else {
            st.connectionNote = en;
        }
    } else {
        s_noticeSince = -1;
    }
}

// The update card's buttons (none pressed: nothing).
void runTitleUpdateAction(const std::optional<gameui::TitleUpdateAction>& action, const std::string& version) {
#if defined(_WIN32)
    if (action == gameui::TitleUpdateAction::ViewChanges)
        drakan_update::viewChanges();
    else if (action == gameui::TitleUpdateAction::Dismiss)
        drakan_update::dismiss();
    else if (action == gameui::TitleUpdateAction::DownloadAndRebuild)
        drakan_update_installer::start(version);
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    (void)version;
    if (action == gameui::TitleUpdateAction::ViewChanges)
        drakan_update_linux::viewChanges();
    else if (action == gameui::TitleUpdateAction::Dismiss)
        drakan_update_linux::dismiss();
    else if (action == gameui::TitleUpdateAction::DownloadAndRebuild)
        drakan_update_linux::start();
#else
    (void)action;
    (void)version;
#endif
}

// Hands this frame's actions on: the EE glue carries out the title / option actions (drakan_menu_screens.inl), the
// netplay API the multiplayer ones; the host handles the mod packs card itself. Then the frame's menu sound.
void dispatchTitleActions(const gameui::TitleFrameOutput& out, gameui::TitleScreen& screen) {
    auto& sh = drakan_menu_screens::shared();
    for (const gameui::TitleAction& a : out.actions) {
        std::fprintf(stderr, "[menu-screens] overlay t=%.3f: title action %s(%d)\n",
                     drakan_menu_screens::clockSeconds(), gameui::titleActionName(a.kind), a.value);
        if (a.kind == gameui::TitleActionKind::ReportIssue)
            drakan_issue::report("Title menu", drakan_game::currentName());
        else if (a.kind == gameui::TitleActionKind::ModsEnable || a.kind == gameui::TitleActionKind::ModsKeepOff ||
                 a.kind == gameui::TitleActionKind::OpenMods)
            titleModsAction(a); // host only: no native press
        else {
            if (a.kind == gameui::TitleActionKind::SelectGame)
                sh.titleChoosing.store(true);
            sh.titleActions.push(a);
        }
    }
    for (const gameui::PauseAction& a : out.optionActions)
        sh.titleOptionActions.push(a);
    for (const gameui::mp::MpAction& a : out.mpActions)
        mpApply(a, screen.multiplayer());
    { // A match started: begin a New Game with the match level standing in for the first one (the intro is skipped
        // by START taps, drakan_input_glue.cpp).
        std::string matchLevel;
        int loadSlot = 0;
        if (drakan_netplay::takeLaunchRequest(matchLevel, loadSlot)) {
            if (loadSlot != 0) { // a co-op save the server sent: the native Load Game path, from the server card
                std::fprintf(stderr, "[menu-screens] multiplayer launch: the server's save of '%s' (slot %d)\n",
                             matchLevel.c_str(), loadSlot);
                sh.titleActions.push({0, gameui::TitleActionKind::Continue, loadSlot});
            } else {
                std::fprintf(stderr, "[menu-screens] multiplayer launch: New Game with '%s'\n", matchLevel.c_str());
                sh.titleActions.push({0, gameui::TitleActionKind::NewGame, 0});
            }
        } else if (drakan_playtest::takeTitleNewGame()) { // the editor's Play (DRAKAN_FAST_START)
            std::fprintf(stderr, "[menu-screens] play test: New Game at once\n");
            sh.titleActions.push({0, gameui::TitleActionKind::NewGame, 0});
        }
    }
    // Actions that press a native row use its own click sound.
    bool titleNative = nativeSound(out.optionActions);
    for (const gameui::TitleAction& a : out.actions)
        titleNative =
            titleNative ||
            (a.kind != gameui::TitleActionKind::QuitToDesktop && a.kind != gameui::TitleActionKind::SelectGame &&
             a.kind != gameui::TitleActionKind::ModsEnable && a.kind != gameui::TitleActionKind::ModsKeepOff &&
             a.kind != gameui::TitleActionKind::OpenMods && a.kind != gameui::TitleActionKind::ReportIssue);
    hostUiSound(out.sound, titleNative);
}
} // namespace

bool titleShown() {
    return drakan_menu_screens::shared().titleActive.load() || g_titleUi.fade > 0.0f;
}

void titleDraw(const dsettings::SettingsOverlay::ScreenFrame& f, bool background) {
    auto& sh = drakan_menu_screens::shared();
    TitleUi& ui = g_titleUi;
    TabUi& tu = g_tabUi;
    const double now = ImGui::GetTime();
    const float dt = ui.lastTime < 0 ? 0.0f : std::clamp(static_cast<float>(now - ui.lastTime), 0.0f, 0.1f);
    ui.lastTime = now;
    // DRAKAN_DEBUG_TITLE_HIDE=1 (test aid): the host title never draws, so the EE watchdog's native fallback runs.
    static const bool debugHide = [] {
        const char* e = std::getenv("DRAKAN_DEBUG_TITLE_HIDE");
        return e && std::atoi(e) > 0;
    }();
    const bool active = sh.titleActive.load();
    const bool show = active && !debugHide;
    const bool visible = show && !sh.titleChild.load() && !sh.titleCovered.load();
    gameui::TitleState st = visible ? sh.titleState() : gameui::TitleState{};
    ui.fade = visible ? std::min(1.0f, ui.fade + dt * 8.0f) : std::max(0.0f, ui.fade - dt * 10.0f);
    if (ui.screen.gameChoicePending()) {
        if (g_overlayView.titleBackdropRevision != gsr::titleBackdropRevision()) {
            // The EE can finish between the window blit and this overlay. Cover that older blit as well.
            ImGui::GetForegroundDrawList()->AddRectFilled({0, 0}, {f.w, f.h}, IM_COL32(0, 0, 0, 255));
            if (!background)
                (void)hostScreenInput(false, false, f.w, f.h);
            if (visible)
                sh.titleDrawn.fetch_add(1);
            return;
        }
        if (!active) { // The Original title's first composed frame takes over from the chooser.
            ui.last = {};
            ui.fade = 0.0f;
        }
    }
    tu.renderer.setFonts(*f.fonts);
    tu.renderer.setSkin(f.skin);
    // DRAKAN_DEBUG_TITLE_PC_PAGES=0 (test aid): the title behaves as if the modern PC Settings pages were missing, so
    // its PC Settings and Open Mods menu rows take the F1 overlay fallback (the pages always exist in this build).
    static const bool debugNoPages = [] {
        const char* e = std::getenv("DRAKAN_DEBUG_TITLE_PC_PAGES");
        return e && e[0] == '0';
    }();
    const auto titleConfig = [&tu] {
        gameui::TitleConfig cfg; // its Theme reads the active skin
        cfg.screen.measure = tu.renderer.measure();
        cfg.pcSettingsPages = cfg.unifiedOptions = g_pcs != nullptr && !debugNoPages;
        cfg.showMultiplayer = drakan_region::supports(drakan_region::Feature::Arena) && drakan_netplay::wanted();
        cfg.showSwitchCampaigns = true; // shown only while more than one game is installed
        cfg.showCoop = drakan_region::supports(drakan_region::Feature::CampaignCoop) && drakan_netplay::wanted();
        return cfg;
    };
    if (visible && sh.titleSession.load() == ui.session && ui.skin != &gameui::activeUiSkin() &&
        !ui.screen.gameChoicePending(st) && ui.screen.page() == gameui::TitlePage::Main) {
        // The game card switched to a campaign with its own menu skin (or back): the theme colours are read when the
        // screen is built, so build it again, on the main page (the choice was just made).
        ui.skin = &gameui::activeUiSkin();
        ui.screen = gameui::TitleScreen(titleConfig());
        ui.screen.open();
        ui.screen.skipGameChoice();
        std::fprintf(stderr, "[menu-screens] title: rebuilt for the menu skin of %s\n",
                     drakan_game::currentName().c_str());
    }
    if (show && sh.titleSession.load() != ui.session) {
        ui.session = sh.titleSession.load();
        ui.reactivated = sh.titleReactivated.load();
        ui.skin = &gameui::activeUiSkin();
        ui.screen = gameui::TitleScreen(titleConfig());
        ui.screen.open();
        { // Back from a match with the session still up: the lobby page again (the next match starts from there).
            const drakan_netplay::State ns = drakan_netplay::state();
            // (Not while a match is loading or running: the shortcut launches, DRAKAN_NET_HOST / _CONNECT, bring the
            // title up under a live session and the lobby page would sit over the level, holding the world.)
            const bool matchOver =
                ns.phase == drakan_netplay::Phase::Lobby || ns.phase == drakan_netplay::Phase::Results;
            if (drakan_netplay::policy::resumeLobby(ns.inSession, ns.conn == drakan_netplay::Conn::Rejected,
                                                    ns.conn == drakan_netplay::Conn::Connected, matchOver)) {
                // A lost session returns here with its error retained. Reopen the lobby so its rejection path
                // shows the reason and issues Leave, completing network/launch/co-op cleanup before another join.
                ui.screen.resumeMultiplayer(mpState(false));
                std::fprintf(stderr, "[menu-screens] title: resumed the multiplayer lobby\n");
            }
        }
        tu.gate.reset();
        ui.fade = std::max(ui.fade, 0.5f);
        std::fprintf(stderr, "[menu-screens] overlay: title session %u opened\n", ui.session);
    }
    if (const uint32_t r = sh.titleReactivated.load(); r != ui.reactivated) {
        ui.reactivated = r;
        ui.screen.reactivate();
    }
    if (show && !ui.screen.isOpen())
        ui.screen.open();
    if (ui.fade <= 0.0f) {
        if (!active && ui.screen.isOpen())
            ui.screen.close();
        if (!background) {
            tu.took = false;
            (void)drakan_input::module().drainHostScreenEvents();
        }
        return;
    }
    const gameui::Viewport vp{0, 0, f.w, f.h};
    const bool take = !background && f.input && visible;
    const bool capture = ui.screen.pcSettingsOpen() && ui.screen.pcSettings().capturing();
    gameui::UiInput in;
    if (!background) {
        if (take && !tu.took)
            tu.gate.reset();
        tu.took = take;
        in = hostScreenInput(take, capture, f.w, f.h, ui.screen.wantsText());
    }
    tu.renderer.setGamepadPrompts(tu.device == gameui::InputDevice::Gamepad);
    if (visible && ui.screen.isOpen()) {
        if (!background && !st.classicGameChoice && !ui.screen.gameChoicePending() &&
            ui.screen.page() == gameui::TitlePage::Main && pollTitleUpdate(st))
            return; // the game closes for the update: nothing more to draw
        setGamePictures(st, f.w, f.h);
        st.multiplayer = mpState(ui.screen.page() == gameui::TitlePage::Multiplayer &&
                                 ui.screen.multiplayer().page() == gameui::mp::MpPage::Join);
        st.pcSettings = pcSettingsSchema(ui.screen.pcSettingsOpen(), now);
        if (modsNoticeWanted() && !g_modsNoticeDone) { // the new packs card: once per run
            const dsettings::ModNoticeContent mc = dsettings::modNoticeContent(harnessMods());
            st.newMods = mc.names;
            st.newModCampaigns = mc.campaigns;
        }
        st.gameChoiceNote =
            dsettings::gameChoiceNoteText(dsettings::gameChoiceNote(harnessMods(), harnessMods().gameChoice()), true);
        st.modsNote = dsettings::unreadablePacksText(harnessMods(), true);
        st.missingModsNote = dsettings::missingPacksText(harnessMods(), true);
        setConnectionNote(st, ui.screen.page() == gameui::TitlePage::Multiplayer, now);
        if ((!st.gameChoiceNote.empty() || !st.modsNote.empty() || !st.missingModsNote.empty() ||
             !st.connectionNote.empty()) &&
            ui.screen.page() == gameui::TitlePage::Main)
            drakan_fpsmeter::setAvoidTop(true); // the note plate sits in the top left corner
        st.now = now;
        st.capturedKey = take && capture ? capturedKey() : std::string();
        const bool noticeBefore = ui.screen.page() == gameui::TitlePage::ModsNotice;
        ui.screen.setIssueReportingVisible(CommonSettingsHost::issueReportingVisible());
        gameui::TitleFrameOutput out = ui.screen.frame(st, in, vp);
        runTitleUpdateAction(out.updateAction, st.updateVersion);
        if (noticeBefore && ui.screen.page() != gameui::TitlePage::ModsNotice)
            g_modsNoticeDone = true; // answered or closed (Esc: asked again on the next start, mods.ini keeps `new`)
        if (ui.screen.page() == gameui::TitlePage::Multiplayer)
            drakan_fpsmeter::setAvoidTop(true); // the multiplayer pages use the top of the window for their titles
        dispatchTitleActions(out, ui.screen);
        if (g_pcs && !out.settings.empty())
            g_pcs->applyAll(out.settings, ui.screen.pcSettings());
        ui.last = std::move(out.draw);
    }
    updateMapPreviews(); // the Multiplayer pages' map pictures (ImageKind::LevelPreview)
    const bool opaque = ui.screen.gameChoicePending() || ui.screen.page() == gameui::TitlePage::GameChoice;
    drawHostList(f, ui.last, now, opaque ? 1.0f : ui.fade, &previewCrop);
    if (visible && ui.last.size() > 0) {
        sh.titleDrawn.fetch_add(1); // the EE watchdog (drakan_menu_screens.inl titleTick)
        if (!ui.screen.gameChoicePending() && sh.titleChoosing.load())
            sh.titleChoosing.store(false);
    }
    if (in.pointerValid && tu.device == gameui::InputDevice::KeyboardMouse && f.input && visible)
        dsettings::drawMenuCursor(in.pointerX, in.pointerY, std::clamp(f.h / 1080.0f, 0.62f, 3.0f));
}

// The Original title menu is the game's own page: with several games installed the host draws a Switch Campaigns button
// over it (mouse click, G or the pad's Back button). It only sets a request; the EE glue (drakan_menu_screens.inl
// titleTick) brings the plain game list back, the same path as at start-up. It takes no input from the game.
bool switchButtonShown() {
    return drakan_menu_screens::shared().switchShown.load();
}
void switchButtonDraw(const dsettings::SettingsOverlay::ScreenFrame& f) {
    if (g_overlayView.titleBackdropRevision != gsr::titleBackdropRevision())
        return;
    auto& sh = drakan_menu_screens::shared();
    TabUi& tu = g_tabUi;
    tu.renderer.setFonts(*f.fonts);
    tu.renderer.setSkin(f.skin);
    const gameui::Viewport vp{0, 0, f.w, f.h};
    const gameui::Rect r = gameui::TitleScreen::switchButtonRect(vp);
    // ImGui is not fed the mouse while the native title owns the input (OverlayEvents: only a screen that wants input
    // is), so the pointer is read from the OS (client area scaled to the back buffer) and the click is the physical
    // left button's press edge.
    ImVec2 mp = ImGui::GetIO().MousePos;
    bool pointerOk = ImGui::IsMousePosValid(&mp);
#ifdef _WIN32
    if (HWND hw = static_cast<HWND>(drakan_win::surface().window)) {
        POINT pt{};
        RECT rc{};
        if (GetCursorPos(&pt) && ScreenToClient(hw, &pt) && GetClientRect(hw, &rc) && rc.right > 0 && rc.bottom > 0) {
            mp = ImVec2(static_cast<float>(pt.x) * f.w / static_cast<float>(rc.right),
                        static_cast<float>(pt.y) * f.h / static_cast<float>(rc.bottom));
            pointerOk = true;
        }
    }
#endif
    const bool hover = pointerOk && r.contains(mp.x, mp.y);
    static bool lHeld = false;
    const bool lDown = drakan_win::focused() && drakan_win::keyDown(drakan_win::vk::LeftButton);
    const bool click = lDown && !lHeld;
    lHeld = lDown;
    static bool gHeld = false;
    const bool gDown = drakan_win::focused() && drakan_win::keyDown('G');
    const bool key = gDown && !gHeld;
    gHeld = gDown;
    const bool pad = ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false);
    if ((hover && click) || key || pad) {
        sh.switchRequest.store(true);
        std::fprintf(stderr, "[menu-screens] Switch Campaigns pressed (%s) at (%.0f, %.0f) of %.0fx%.0f\n",
                     hover && click ? "click"
                     : key          ? "G"
                                    : "pad",
                     mp.x, mp.y, f.w, f.h);
    }
    { // Test aid: DRAKAN_DEBUG_SWITCH_CLICK=<seconds> presses the button once when the log clock passes it.
        static const double at = [] {
            const char* e = std::getenv("DRAKAN_DEBUG_SWITCH_CLICK");
            return e ? std::atof(e) : -1.0;
        }();
        static bool done = false;
        if (at >= 0 && !done && drakan_menu_screens::clockSeconds() >= at) {
            done = true;
            sh.switchRequest.store(true);
        }
    }
    gameui::ScreenConfig cfg;
    cfg.measure = tu.renderer.measure();
    drawHostList(f, gameui::TitleScreen::drawSwitchButton(vp, hover, cfg), ImGui::GetTime(), 1.0f, {});
}

namespace {
std::atomic<uint64_t> g_campaignTitleBackdrop{0};

// The campaign title uses its background first, then the same cover files as the game card.
uint32_t titlePictureId(const drakan_game::GameInfo& g) {
    if (g.kind == drakan_game::Game::Drakan)
        return 0;
    for (const char* kind : {"background-", "campaign-", "game-"})
        if (const uint32_t id = mapPreviewId(kind + g.id); id != 0)
            return id;
    return 0;
}

} // namespace

gameui::ImageRef campaignTitleBackdrop() {
    return gameui::ImageRef::fromHandle(g_campaignTitleBackdrop.load());
}

void syncTitleBackdrop() {
    static bool s_preloaded = false;
    const std::vector<drakan_game::GameInfo> games = drakan_game::games();
    if (!s_preloaded) { // decode every campaign's picture now, so choosing one on the game card swaps the art at once
        s_preloaded = true;
        for (const drakan_game::GameInfo& g : games)
            if (const uint32_t picture = titlePictureId(g); picture != 0)
                gsr::preloadTitleBackdropImage(previewPath(picture));
    }
    const auto& game = games[static_cast<size_t>(drakan_game::currentIndex())];
    const bool campaign = game.kind != drakan_game::Game::Drakan;
    const uint32_t picture = titlePictureId(game);
    const std::string path = picture != 0 ? previewPath(picture) : std::string{};
    gsr::setTitleBackdropImage(campaign, path);
    const auto backdrop = campaign ? gameui::ImageRef{gameui::ImageKind::LevelPreview, picture} : gameui::ImageRef{};
    g_campaignTitleBackdrop.store(backdrop.handle());
    const char* fallback = campaign ? "black" : "the disc's";
    std::fprintf(stderr, "[menu-screens] title art: %s\n", path.empty() ? fallback : path.c_str());
}
} // namespace drakan_settings_host::detail
#endif // PS2X_HAVE_DRAKAN_SETTINGS
