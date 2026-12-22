#include "gameui/Multiplayer.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>

#include "Paint.h"
#include "common/DiscLevels.h"
#include "gameui/MenuText.h"
#include "gameui/PauseScreen.h"

namespace gameui::mp {

namespace {

Rect hostCard(int i, int count); // defined with the page drawing below

constexpr float kPanelH = 840, kPanelY = 150, kPad = 28;
constexpr float kRowH = 46, kRowStep = 52;
constexpr int kVisibleList = 8; // Join: servers shown at once
constexpr int kVisibleMaps = 8; // Host: maps shown at once
constexpr float kRosterWidth = 1020;

int lobbyColumns(const MpState& st) {
    return st.mode == GameMode::TeamDeathmatch ? std::clamp(st.teamCount, 2, 4) : 1;
}
constexpr size_t kNameMax = 24, kServerNameMax = 32, kAddrMax = 64, kPasswordMax = 24, kChatMax = 120;
int wrapIdx(int v, int n) {
    return n <= 0 ? 0 : ((v % n) + n) % n;
}

std::string tr(std::string_view s) {
    return menuTextOrSelf(s);
}

// A level name as the game stores it ("Level 1A - Surdana"): only the place after the dash is translated.
std::string levelName(const std::string& name) {
    const size_t dash = name.find(" - ");
    return dash == std::string::npos ? name : name.substr(0, dash) + " - " + tr(name.substr(dash + 3));
}

std::string limitText(int v, const char* unit) {
    return v <= 0 ? tr("No Limit") : std::to_string(v) + tr(unit);
}

const char* kNameChars = " abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:-_";

} // namespace

const char* modeName(GameMode m) {
    switch (m) {
        case GameMode::Deathmatch:
            return "Deathmatch";
        case GameMode::TeamDeathmatch:
            return "Team Deathmatch";
        case GameMode::DragonsDuel:
            return "Dragon's Duel";
        case GameMode::DragonMaster:
            return "Dragon Master";
        case GameMode::Coop:
            return "Co-op";
        case GameMode::Count:
            break;
    }
    return "?";
}

static LevelGroup dragonGroup(GameMode mode) {
    switch (mode) {
        case GameMode::DragonsDuel:
            return LevelGroup::Air;
        case GameMode::DragonMaster:
            return LevelGroup::DragonMaster;
        default:
            return LevelGroup::All;
    }
}

const char* dragonModeName(LevelGroup group) {
    switch (group) {
        case LevelGroup::Air:
            return modeName(GameMode::DragonsDuel);
        case LevelGroup::DragonMaster:
            return modeName(GameMode::DragonMaster);
        default:
            return "";
    }
}

bool LevelEntry::supports(GameMode mode, const std::string& modeId) const {
    if (!modeId.empty())
        return std::find(modeIds.begin(), modeIds.end(), modeId) != modeIds.end();
    const LevelGroup group = dragonGroup(mode);
    if (group != LevelGroup::All)
        return arena && ootfGroup == group;
    return modes == 0 || (modes & (1u << static_cast<unsigned>(mode))) != 0;
}

const char* mpActionName(MpActionKind k) {
    switch (k) {
        case MpActionKind::HostMatch:
            return "HostMatch";
        case MpActionKind::JoinMatch:
            return "JoinMatch";
        case MpActionKind::Leave:
            return "Leave";
        case MpActionKind::StartMatch:
            return "StartMatch";
        case MpActionKind::SetReady:
            return "SetReady";
        case MpActionKind::RefreshLan:
            return "RefreshLan";
        case MpActionKind::SaveProfile:
            return "SaveProfile";
        case MpActionKind::Close:
            return "Close";
        case MpActionKind::SendChat:
            return "SendChat";
        case MpActionKind::SetCharacter:
            return "SetCharacter";
        case MpActionKind::KickPlayer:
            return "KickPlayer";
    }
    return "?";
}

std::vector<LevelEntry> vanillaLevels() {
    std::vector<LevelEntry> v;
    for (const auto& s : drakan::common::discCampaignLevels()) {
        LevelEntry e;
        e.name = s;
        const size_t dash = s.find(" - ");
        e.title = dash == std::string::npos ? s : s.substr(6, dash - 6) + "  " + tr(s.substr(dash + 3));
        v.push_back(std::move(e));
    }
    return v;
}

std::vector<CharacterEntry> placeholderCharacters() {
    // No invented characters or class ids when the runtime catalogue is unavailable.
    return {{0, "Rynn", "Rynn", "The dragon rider.", false}};
}

const std::vector<std::string>& dragonSkinNames() {
    static const std::vector<std::string> v = {"Arokh (original)"};
    return v;
}
const std::vector<std::string>& colourNames() {
    static const std::vector<std::string> v = {"Crimson", "Azure", "Emerald", "Gold",
                                               "Violet",  "Amber", "Silver",  "Onyx"};
    return v;
}
Color colourRgba(int i) {
    static const Color c[] = {rgba(196, 40, 36),  rgba(60, 120, 214), rgba(58, 164, 96),   rgba(222, 186, 70),
                              rgba(138, 84, 200), rgba(222, 128, 40), rgba(190, 196, 204), rgba(40, 38, 44)};
    return c[wrapIdx(i, 8)];
}

} // namespace gameui::mp

namespace gameui::design::mp {
Rect panel() {
    return {(kDesignW - 1100) * 0.5f, gameui::mp::kPanelY, 1100, gameui::mp::kPanelH};
}
float rowH() {
    return gameui::mp::kRowH;
}
float rowStep() {
    return gameui::mp::kRowStep;
}
Rect firstRow() {
    const Rect p = panel();
    return {p.x + gameui::mp::kPad, p.y + 96, p.w - 2 * gameui::mp::kPad, gameui::mp::kRowH};
}
Rect titleRect() {
    const Rect p = panel();
    return {p.x + gameui::mp::kPad, p.y + 20, p.w - 2 * gameui::mp::kPad, 56};
}
} // namespace gameui::design::mp

namespace gameui::mp {

MultiplayerScreen::MultiplayerScreen(MpConfig cfg) : cfg_(std::move(cfg)) {}

// Which game modes the screen's scope offers: the Multiplayer menu has no Co-op, the campaign's Co-op flow only has it.
static bool scopeAllows(MpScope sc, GameMode m) {
    return sc == MpScope::Any || (sc == MpScope::Coop) == (m == GameMode::Coop);
}

void MultiplayerScreen::open(const MpState& st, MpScope scope) {
    open_ = true;
    scope_ = scope;
    if (scope == MpScope::Coop) {
        if (!host_.coop)
            host_.levelGroup = LevelGroup::All;
        host_.coop = true;
        host_.mode = GameMode::Coop;
        host_.modeId.clear();
        host_.modeTeam = false;
    } else if (scope == MpScope::Versus && host_.coop) {
        host_.levelGroup = LevelGroup::All;
        host_.coop = false;
        host_.mode = host_.teams >= 2 ? GameMode::TeamDeathmatch : GameMode::Deathmatch;
    }
    page_ = MpPage::Menu;
    lobbyActive_ = false;
    lobbyFocused_ = false;
    rows_.clear();
    focus_ = 0;
    hover_ = -1;
    editing_ = false;
    if (!profileSeeded_ && !st.defaultName.empty()) {
        setup_.name = st.defaultName.substr(0, kNameMax);
        setup_.colour = st.defaultColour;
        setup_.model = st.defaultModel;
        profileSeeded_ = true;
    }
    setup_.character = selectedCharacter(st).classId;
    host_.level = 0;
    levelScroll_ = 0;
    chatInput_.clear();
    buildRows(st);
}

void MultiplayerScreen::openLobby(const MpState& st) {
    open(st, st.mode == GameMode::Coop ? MpScope::Coop : MpScope::Versus);
    setPage(MpPage::Lobby, st);
}

void MultiplayerScreen::close() {
    open_ = false;
    editing_ = false;
}

void MultiplayerScreen::setPage(MpPage p, const MpState& st) {
    page_ = p;
    lobbyActive_ = false;
    lobbyFocused_ = false;
    focus_ = 0;
    rows_.clear(); // the old page's rows must not steer the new focus
    editing_ = false;
    mapListMode_ = false;
    autoChar_ = -1;
    listScroll_ = 0;
    buildRows(st);
    ensureFocus();
}

bool MultiplayerScreen::navigable(int i) const {
    if (i < 0 || i >= rowCount())
        return false;
    const Row& r = rows_[static_cast<size_t>(i)];
    return r.kind != RowKind::Info && r.enabled;
}

void MultiplayerScreen::ensureFocus() {
    if (navigable(focus_))
        return;
    for (int i = 0; i < rowCount(); ++i)
        if (navigable(i)) {
            focus_ = i;
            return;
        }
    focus_ = 0;
}

void MultiplayerScreen::moveFocus(int dir) {
    for (int i = focus_ + dir; i >= 0 && i < rowCount(); i += dir)
        if (navigable(i)) {
            focus_ = i;
            return;
        }
}

static const std::vector<LevelEntry>& levelsOf(const MpState& st) {
    static const std::vector<LevelEntry> vanilla = vanillaLevels();
    return st.levels.empty() ? vanilla : st.levels;
}

static std::string levelGroupName(LevelGroup group, bool arenas) {
    switch (group) {
        case LevelGroup::All:
            return tr(arenas ? "All Maps" : "All Levels");
        case LevelGroup::BuiltIn:
            return tr(arenas ? "Arenas" : "Disc levels");
        case LevelGroup::Custom:
            return tr(arenas ? "Custom maps" : "Custom levels");
        case LevelGroup::Air:
            return tr("Air Only");
        case LevelGroup::Ground:
            return tr("Ground Only");
        case LevelGroup::DragonMaster:
            return tr("Master of the Dragon");
    }
    return "";
}

static std::vector<LevelGroup> hostGroups(const MpState& st, bool arenas) {
    std::vector<LevelGroup> groups = {LevelGroup::All, LevelGroup::BuiltIn, LevelGroup::Custom};
    if (arenas)
        for (const LevelGroup group : {LevelGroup::Air, LevelGroup::Ground, LevelGroup::DragonMaster})
            if (std::any_of(st.arenas.begin(), st.arenas.end(),
                            [group](const LevelEntry& e) { return e.ootfGroup == group; }))
                groups.push_back(group);
    return groups;
}

static bool canSelectMode(GameMode mode, const MpState& state, MpScope scope) {
    if (mode == GameMode::Count || !scopeAllows(scope, mode))
        return false;
    return dragonGroup(mode) == LevelGroup::All ||
           std::any_of(state.arenas.begin(), state.arenas.end(),
                       [mode](const LevelEntry& level) { return level.supports(mode); });
}

// The Host page's Level Group: map source or a rules group carried by the level pack.
// Deathmatch maps are multiplayer arenas (`st.arenas`) with the campaign levels as the fallback until the arena
// definitions exist; Co-op always plays campaign levels.
std::vector<LevelEntry> MultiplayerScreen::groupLevels(const MpState& st) const {
    std::vector<LevelEntry> out;
    const bool arenas = !host_.coop && !st.arenas.empty();
    const LevelGroup group = host_.levelGroup;
    for (const LevelEntry& e : arenas ? st.arenas : levelsOf(st))
        if (group == LevelGroup::All || (group == LevelGroup::BuiltIn && !e.custom) ||
            (group == LevelGroup::Custom && e.custom) || (arenas && e.ootfGroup == group))
            out.push_back(e);
    return out;
}

GameMode MultiplayerScreen::hostMode() const {
    if (host_.coop)
        return GameMode::Coop;
    if (!host_.modeId.empty()) // a custom mode brings its own base rules
        return host_.modeTeam ? GameMode::TeamDeathmatch : GameMode::Deathmatch;
    return host_.teams >= 2 ? GameMode::TeamDeathmatch : GameMode::Deathmatch;
}

// The custom modes the chosen map can play (Game Mode row); none for co-op and for campaign levels.
std::vector<const ModeEntry*> MultiplayerScreen::modesForMap(const MpState& st) const {
    std::vector<const ModeEntry*> out;
    if (host_.coop)
        return out;
    const LevelEntry map = hostMap(st);
    for (const ModeEntry& m : st.modes)
        if (std::find(map.modeIds.begin(), map.modeIds.end(), m.id) != map.modeIds.end())
            out.push_back(&m);
    return out;
}

// Every player may pick any character supplied by the runtime, including Rynn.
std::vector<CharacterEntry> MultiplayerScreen::allowedCharacters(const MpState& st) const {
    return st.characters.empty() ? placeholderCharacters() : st.characters;
}

CharacterEntry MultiplayerScreen::selectedCharacter(const MpState& st) const {
    const std::vector<CharacterEntry> ok = allowedCharacters(st);
    const int want = st.selfCharacter >= 0 ? st.selfCharacter : setup_.character;
    for (const CharacterEntry& c : ok)
        if (c.classId == want)
            return c;
    return ok.empty() ? CharacterEntry{} : ok.front();
}

LevelEntry MultiplayerScreen::hostMap(const MpState& st) const {
    const std::vector<LevelEntry> lv = groupLevels(st);
    if (lv.empty())
        return {};
    return lv[static_cast<size_t>(wrapIdx(host_.level, static_cast<int>(lv.size())))];
}

// The maps whose pictures the current page wants (the glue loads them): the Host list's visible maps, the selected
// server's map is a level name only (no id), the lobby's map likewise.
std::vector<uint32_t> MultiplayerScreen::previewRequests(const MpState& st) const {
    std::vector<uint32_t> ids;
    if (page_ != MpPage::Host)
        return ids;
    const std::vector<LevelEntry> lv = groupLevels(st);
    const int n = static_cast<int>(lv.size());
    for (int i = std::max(0, levelScroll_); i < std::min(n, levelScroll_ + kVisibleMaps); ++i)
        if (lv[static_cast<size_t>(i)].previewId)
            ids.push_back(lv[static_cast<size_t>(i)].previewId);
    const LevelEntry cur = hostMap(st);
    if (cur.previewId && std::find(ids.begin(), ids.end(), cur.previewId) == ids.end())
        ids.push_back(cur.previewId);
    return ids;
}

bool MultiplayerScreen::selectMode(GameMode m, const MpState& st) {
    if (!canSelectMode(m, st, scope_))
        return false;
    const LevelGroup group = dragonGroup(m);
    if (group != LevelGroup::All)
        host_.levelGroup = group;
    else if (host_.coop != (m == GameMode::Coop) || *dragonModeName(host_.levelGroup))
        host_.levelGroup = LevelGroup::All;
    host_.coop = m == GameMode::Coop;
    host_.modeId.clear();
    host_.modeTeam = false;
    if (m == GameMode::Deathmatch)
        host_.teams = 0;
    else if (m == GameMode::TeamDeathmatch && host_.teams < 2)
        host_.teams = 2;
    host_.mode = hostMode();
    host_.level = 0;
    if (group != LevelGroup::All) {
        const auto levels = groupLevels(st);
        const auto compatible = std::find_if(levels.begin(), levels.end(),
                                             [this](const LevelEntry& level) { return level.supports(host_.mode); });
        if (compatible != levels.end())
            host_.level = static_cast<int>(compatible - levels.begin());
    }
    levelScroll_ = 0;
    buildRows(st);
    return true;
}

// Join list: LAN answers sorted by ping (lowest first), then the Add Server entries ("+" prefix, white).
void MultiplayerScreen::buildEntries(const MpState& st) {
    entries_.clear();
    std::vector<LanServer> lan = st.lan;
    std::stable_sort(lan.begin(), lan.end(),
                     [](const LanServer& a, const LanServer& b) { return a.pingMs < b.pingMs; });
    for (const LanServer& s : lan) {
        JoinEntry e;
        e.name = s.name.empty() ? s.host : s.name;
        e.level = s.level;
        e.address = s.host + ":" + std::to_string(s.port);
        e.players = s.players;
        e.maxPlayers = s.maxPlayers;
        e.pingMs = s.pingMs;
        e.locked = s.passwordProtected;
        e.mods = s.mods;
        e.modeLabel = s.modeLabel.empty() ? modeName(s.mode) : s.modeLabel;
        e.known = true;
        entries_.push_back(std::move(e));
    }
    for (const std::string& a : custom_) {
        JoinEntry e;
        e.name = "+" + a;
        e.address = a;
        e.custom = true;
        entries_.push_back(std::move(e));
    }
}

void MultiplayerScreen::buildRows(const MpState& st) {
    // Rows come and go (players join, buttons enable): the focus follows the row, not its index.
    const bool keep = focus_ >= 0 && focus_ < rowCount();
    const RowId keepId = keep ? rows_[static_cast<size_t>(focus_)].id : RowId::MenuBack;
    const int keepIndex = keep ? rows_[static_cast<size_t>(focus_)].index : 0;
    rows_.clear();
    const Rect first = design::mp::firstRow();
    float y = first.y;
    const auto add = [&](RowId id, RowKind kind, std::string label, std::string value = {}, bool enabled = true,
                         int index = 0) {
        Row r;
        r.id = id;
        r.kind = kind;
        r.index = index;
        r.label = std::move(label);
        r.value = std::move(value);
        r.enabled = enabled;
        r.rect = {first.x, y, first.w, kRowH}; // placed by layoutRows
        y += kRowStep;
        rows_.push_back(std::move(r));
    };
    const bool net = st.available;
    const auto pick = [](const std::vector<std::string>& v, int i) {
        return v[static_cast<size_t>(wrapIdx(i, static_cast<int>(v.size())))];
    };
    switch (page_) {
        case MpPage::Menu: // the OotF "Multiplayer" screen: Player Name, Player Color, skins, buttons
            add(RowId::MenuName, RowKind::Text, tr("Player Name"), setup_.name);
            add(RowId::MenuColour, RowKind::Choice, tr("Player Color"), tr(pick(colourNames(), setup_.colour)));
            add(RowId::MenuHumanSkin, RowKind::Choice, tr("Character"), tr(selectedCharacter(st).name),
                allowedCharacters(st).size() > 1);
            add(RowId::MenuDragonSkin, RowKind::Choice, tr("Dragon Appearance"), tr("Arokh (original)"), false);
            add(RowId::MenuHost, RowKind::Action, tr("Host Game"), {}, net);
            add(RowId::MenuJoin, RowKind::Action, tr("Join Game"), {}, net);
            add(RowId::MenuBack, RowKind::Action, tr("Back"));
            break;
        case MpPage::Host: {
            const std::vector<LevelEntry> levels = groupLevels(st);
            host_.level = wrapIdx(host_.level, static_cast<int>(levels.size()));
            if (host_.level < levelScroll_)
                levelScroll_ = host_.level;
            if (host_.level >= levelScroll_ + kVisibleMaps)
                levelScroll_ = host_.level - kVisibleMaps + 1;
            levelScroll_ = std::clamp(levelScroll_, 0, std::max(0, static_cast<int>(levels.size()) - kVisibleMaps));
            // A custom mode that does not fit this map (or this game type) drops back to the standard rules.
            const std::vector<const ModeEntry*> fits = modesForMap(st);
            const ModeEntry* mode = nullptr;
            for (const ModeEntry* m : fits)
                if (m->id == host_.modeId)
                    mode = m;
            if (!mode && !host_.modeId.empty()) {
                host_.modeId.clear();
                host_.modeTeam = false;
            }
            if (mode) { // its rules fix the type, the limits and the teams
                host_.modeTeam = mode->teamBase;
                host_.teams = mode->teamBase ? std::max(2, mode->teams) : 0;
                host_.fragLimit = mode->fragLimit;
                host_.timeLimitMin = (mode->timeLimitSec + 59) / 60;
            }
            const bool team = host_.teams >= 2;
            const bool arenas = !host_.coop && !st.arenas.empty();
            const std::string group = levelGroupName(host_.levelGroup, arenas);
            const LevelGroup levelRules =
                levels.empty() ? LevelGroup::All : levels[static_cast<size_t>(host_.level)].ootfGroup;
            const std::string lvl = levels.empty() ? tr("none") : levels[static_cast<size_t>(host_.level)].title;
            add(RowId::HostName, RowKind::Text, tr("Server Name"), host_.serverName);
            add(RowId::HostPassword, RowKind::Text, tr("Password"),
                host_.password.empty() ? tr("open") : std::string(host_.password.size(), '*'));
            // The Original campaign form only has session settings. Keep its focus order the same as its drawn rows.
            const bool campaignForm = cfg_.screen.original && scope_ == MpScope::Coop;
            if (campaignForm)
                add(RowId::HostMax, RowKind::Number, tr("Maximum Number of Players"), std::to_string(host_.maxPlayers));
            add(RowId::HostGroup, RowKind::Choice, tr("Level Group"), group);
            add(RowId::HostLevel, RowKind::Choice, tr(arenas ? "Map" : "Starting Level"),
                lvl + (!levels.empty() && levels[static_cast<size_t>(host_.level)].custom ? tr("  (custom)") : ""));
            const bool coop = host_.coop;
            if (!campaignForm) {
                add(RowId::HostType, RowKind::Choice, tr("Game Type"),
                    host_.coop ? tr("Co-op") : tr(team ? "Team Deathmatch" : "Deathmatch"), scope_ == MpScope::Any);
                add(RowId::HostMode, RowKind::Choice, tr("Game Mode"),
                    host_.coop                      ? std::string("-")
                    : mode                          ? mode->name
                    : levelRules != LevelGroup::All ? levelGroupName(levelRules, true)
                    : fits.empty()                  ? tr("Standard  (no modes for this map)")
                                                    : tr("Standard"),
                    !host_.coop && !fits.empty());
                add(RowId::HostMax, RowKind::Number, tr("Maximum Number of Players"), std::to_string(host_.maxPlayers));
                // Co-op has no kills, time or teams: the rows stay (the form keeps its shape) but are greyed. A custom
                // mode fixes them as well (shown with the mode's values; the limit counts the mode's points).
                const bool fixed = coop || mode;
                add(RowId::HostFrag, RowKind::Number, tr(mode ? "Score Limit" : "Kills Limit"),
                    coop ? std::string("-") : limitText(host_.fragLimit, ""), !fixed);
                add(RowId::HostTime, RowKind::Number, tr("Time Limit"),
                    coop ? std::string("-") : limitText(host_.timeLimitMin, " minutes"), !fixed);
                add(RowId::HostTeams, RowKind::Number, tr("Number of Teams"),
                    coop               ? std::string("-")
                    : host_.teams == 0 ? tr("No Teams")
                                       : std::to_string(host_.teams),
                    !fixed);
                const bool friendlyFire = mode ? mode->friendlyFire : host_.friendlyFire;
                add(RowId::HostFriendly, RowKind::Toggle, tr("Friendly Fire?"),
                    !coop && team && friendlyFire ? tr("Yes") : tr("No"), !fixed && team);
                if (!cfg_.screen.original)
                    add(RowId::HostRegister, RowKind::Toggle, tr("Register With Master Servers?"),
                        tr("No  (servers are gone)"), false);
            }
            const LevelEntry* selected = levels.empty() ? nullptr : &levels[static_cast<size_t>(host_.level)];
            const int slots = selected && selected->maxPlayers > 0 ? std::min(host_.maxPlayers, selected->maxPlayers)
                                                                   : host_.maxPlayers;
            add(RowId::HostStart, RowKind::Action, tr("Begin Game"), {},
                net && selected && (coop || host_.teams <= slots) && selected->supports(hostMode(), host_.modeId));
            add(RowId::HostBack, RowKind::Action, tr("Back"));
            break;
        }
        case MpPage::Join: {
            buildEntries(st);
            const int n = static_cast<int>(entries_.size());
            selectedServer_ = n ? std::clamp(selectedServer_, 0, n - 1) : 0;
            const bool hasSel = n > 0;
            add(RowId::JoinHeader, RowKind::Info, "");
            if (n == 0)
                add(RowId::LobbyInfo, RowKind::Info,
                    st.lanScanning ? tr("Searching the local network ...")
                                   : tr("No servers found. Refresh, or Add Server."));
            for (int i = listScroll_; i < std::min(n, listScroll_ + kVisibleList); ++i)
                add(RowId::JoinServer, RowKind::List, entries_[static_cast<size_t>(i)].name, {}, true, i);
            add(RowId::JoinRefresh, RowKind::Action, st.lanScanning ? tr("Refresh (searching ...)") : tr("Refresh"));
            if (addingServer_) {
                add(RowId::JoinNewAddress, RowKind::Text, tr("Server Address (IP:port)"), newAddress_);
            } else {
                add(RowId::JoinAdd, RowKind::Action, tr("Add Server"));
            }
            add(RowId::JoinInfo, RowKind::Action, showInfo_ ? tr("Hide Server Info") : tr("Server Info"), {}, hasSel);
            add(RowId::JoinPassword, RowKind::Text, tr("Password"),
                joinPassword_.empty() ? tr("none") : std::string(joinPassword_.size(), '*'));
            add(RowId::JoinConnect, RowKind::Action, tr("Connect"), {}, net && hasSel);
            add(RowId::JoinBack, RowKind::Action, tr("Back"));
            break;
        }
        case MpPage::Lobby: {
            const std::string mode = st.modeName.empty() ? tr(modeName(st.mode)) : st.modeName;
            add(RowId::LobbyInfo, RowKind::Info,
                (st.serverName.empty() ? tr("Match") : st.serverName) + "   " + mode + "   " +
                    (st.level.empty() ? std::string("-") : levelName(st.level)));
            std::string limits =
                st.mode == GameMode::Coop
                    ? tr("Players ") + std::to_string(st.roster.size()) + "/" + std::to_string(st.maxPlayers)
                    : tr(st.modeId.empty() ? "Kills limit " : "Score limit ") + limitText(st.fragLimit, "") +
                          tr("   Time limit ") + limitText(st.timeLimitMin, " min") + tr("   Players ") +
                          std::to_string(st.roster.size()) + "/" + std::to_string(st.maxPlayers);
            add(RowId::LobbyInfo, RowKind::Info, limits);
            if (!st.message.empty())
                add(RowId::LobbyInfo, RowKind::Info, st.message);
            int i = 0;
            for (const RosterRow& p : st.roster)
                add(RowId::LobbyPlayer, RowKind::Info, p.name, {}, true, i++);
            const bool lobby = st.conn == Conn::Connected && st.phase == MatchPhaseView::Lobby;
            add(RowId::LobbyCharacter, RowKind::Choice, tr("Character"), tr(selectedCharacter(st).name),
                lobby && allowedCharacters(st).size() > 1);
            add(RowId::LobbyReady, RowKind::Toggle, tr("Ready"), st.selfReady ? tr("Ready") : tr("Not ready"), lobby);
            if (st.hosting)
                add(RowId::LobbyStart, RowKind::Action, tr("Start Match"), {}, lobby && !st.roster.empty());
            if (st.hosting ||
                std::any_of(st.roster.begin(), st.roster.end(), [](const RosterRow& p) { return p.self && p.host; })) {
                const std::vector<const RosterRow*> others = [&] {
                    std::vector<const RosterRow*> o;
                    for (const RosterRow& pl : st.roster)
                        if (!pl.self)
                            o.push_back(&pl);
                    return o;
                }();
                kickIdx_ = others.empty() ? 0 : wrapIdx(kickIdx_, static_cast<int>(others.size()));
                add(RowId::LobbyKick, RowKind::Choice, tr("Kick player"),
                    others.empty() ? tr("nobody else") : others[static_cast<size_t>(kickIdx_)]->name,
                    st.conn == Conn::Connected && !others.empty());
            }
            add(RowId::LobbyLeave, RowKind::Action, tr("Leave"));
            add(RowId::LobbyChat, RowKind::Text, tr("Chat"), chatInput_, lobby);
            break;
        }
    }
    layoutRows(st);
    if (keep)
        for (int i = 0; i < rowCount(); ++i)
            if (rows_[static_cast<size_t>(i)].id == keepId && rows_[static_cast<size_t>(i)].index == keepIndex) {
                focus_ = i;
                break;
            }
    ensureFocus();
    if (mapListMode_ &&
        !(focus_ >= 0 && focus_ < rowCount() && rows_[static_cast<size_t>(focus_)].id == RowId::HostLevel))
        mapListMode_ = false; // the focus left the Map row (pointer, Left / Right ...)
}

int MultiplayerScreen::rowOf(RowId id) const {
    for (int i = 0; i < rowCount(); ++i)
        if (rows_[static_cast<size_t>(i)].id == id)
            return i;
    return -1;
}

// Places every row on the page's design canvas (1920 x 1080): the Menu form left with the character preview right, the
// Host fields in two columns with the map list, the Join table with the details pane, the Lobby roster with the chat.
void MultiplayerScreen::layoutRows(const MpState& st) {
    int infoOrd = 0;
    const int columns = lobbyColumns(st);
    const auto column = [columns](const RosterRow& pl) { return std::clamp(pl.team, 0, columns - 1); };
    int counts[4] = {}, ordinals[4] = {};
    for (const auto& pl : st.roster)
        ++counts[column(pl)];
    for (Row& r : rows_) {
        if (cfg_.screen.original && page_ == MpPage::Menu) {
            switch (r.id) {
                case RowId::MenuHost:
                    r.rect = {322, 606, 620, 76};
                    break;
                case RowId::MenuJoin:
                    r.rect = {322, 702, 620, 76};
                    break;
                case RowId::MenuBack:
                    r.rect = {266, 882, 340, 66};
                    break;
                default:
                    r.rect = {290,
                              254 + static_cast<float>(static_cast<int>(r.id) - static_cast<int>(RowId::MenuName)) * 76,
                              686, 64};
                    break;
            }
            continue;
        }
        if (cfg_.screen.original && page_ == MpPage::Host && scope_ == MpScope::Coop) {
            switch (r.id) {
                case RowId::HostName:
                    r.rect = {102, 158, 790, 60};
                    break;
                case RowId::HostPassword:
                    r.rect = {102, 224, 790, 60};
                    break;
                case RowId::HostMax:
                    r.rect = {102, 290, 790, 60};
                    break;
                case RowId::HostGroup:
                    r.rect = {102, 356, 790, 60};
                    break;
                case RowId::HostLevel:
                    r.rect = {102, 444, 790, 522};
                    break;
                case RowId::HostStart:
                    r.rect = {956, 892, 484, 76};
                    break;
                case RowId::HostBack:
                    r.rect = {1464, 892, 352, 76};
                    break;
                default:
                    break;
            }
            continue;
        }
        switch (r.id) {
            case RowId::MenuName:
            case RowId::MenuColour:
            case RowId::MenuHumanSkin:
            case RowId::MenuDragonSkin:
                r.rect = {80, 150 + static_cast<float>(static_cast<int>(r.id) - static_cast<int>(RowId::MenuName)) * 76,
                          900, 64};
                break;
            case RowId::MenuHost:
                r.rect = {80, 480, 900, 80};
                break;
            case RowId::MenuJoin:
                r.rect = {80, 572, 900, 80};
                break;
            case RowId::MenuBack:
                r.rect = {80, 910, 900, 64};
                break;
            case RowId::HostName:
                r.rect = {80, 288, 540, 52};
                break;
            case RowId::HostPassword:
                r.rect = {80, 348, 540, 52};
                break;
            case RowId::HostGroup:
                r.rect = {80, 408, 540, 52};
                break;
            case RowId::HostLevel:
                r.rect = {80, 468, 540, 522};
                break;
            case RowId::HostType:
            case RowId::HostMode:
            case RowId::HostMax:
            case RowId::HostFrag:
            case RowId::HostTime:
            case RowId::HostTeams:
            case RowId::HostFriendly:
            case RowId::HostRegister: {
                const int k = static_cast<int>(r.id) - static_cast<int>(RowId::HostType);
                // the ids run Type, Mode, Max, Frag, Time, Teams, Friendly, Register
                r.rect = {640, 288 + static_cast<float>(k) * 60, 560, 52};
                break;
            }
            case RowId::HostStart:
                r.rect = {640, 850, 560, 70};
                break;
            case RowId::HostBack:
                r.rect = {640, 930, 560, 60};
                break;
            case RowId::JoinHeader:
                r.rect = {80, 150, 1160, 40};
                break;
            case RowId::JoinServer:
                r.rect = {80, 196 + static_cast<float>(r.index - listScroll_) * 62, 1160, 56};
                break;
            case RowId::JoinRefresh:
                r.rect = {80, 716, 572, 60};
                break;
            case RowId::JoinAdd:
            case RowId::JoinNewAddress:
                r.rect = {668, 716, 572, 60};
                break;
            case RowId::JoinInfo:
                r.rect = {80, 784, 572, 60};
                break;
            case RowId::JoinPassword:
                r.rect = {668, 784, 572, 60};
                break;
            case RowId::JoinConnect:
                r.rect = {80, 856, 572, 76};
                break;
            case RowId::JoinBack:
                r.rect = {668, 856, 572, 76};
                break;
            case RowId::LobbyInfo:
                if (page_ == MpPage::Join)
                    r.rect = {80, 196, 1160, 56};
                else {
                    r.rect = {80, 128 + static_cast<float>(infoOrd) * 30, 1000, 30};
                    ++infoOrd;
                }
                break;
            case RowId::LobbyPlayer: {
                const int col = column(st.roster[static_cast<size_t>(r.index)]);
                const float width = kRosterWidth / static_cast<float>(columns);
                const float top = columns > 1 ? 276.0f : 262.0f;
                const float step =
                    std::min(columns > 1 ? 56.0f : 50.0f, (668.0f - top) / static_cast<float>(counts[col]));
                r.rect = {80 + static_cast<float>(col) * width, top + static_cast<float>(ordinals[col]++) * step,
                          width - (columns > 1 ? 12.0f : 0.0f), step - (step < 36 ? 3.0f : 6.0f)};
                break;
            }
            case RowId::LobbyChat:
                r.rect = {1156, 770, 668, 48};
                break;
            case RowId::LobbyCharacter:
                r.rect = {430, 912, 650, 60};
                break;
            case RowId::LobbyReady:
                r.rect = {1140, 850, st.hosting ? 340.0f : 700.0f, 64};
                break;
            case RowId::LobbyKick:
                r.rect = {1140, 706, 700, 56};
                break;
            case RowId::LobbyStart:
                r.rect = {1500, 850, 340, 64};
                break;
            case RowId::LobbyLeave:
                r.rect = {1140, 926, 700, 56};
                break;
        }
    }
}

Rect MultiplayerScreen::fieldControl(const Row& row) const {
    const Rect r = row.rect;
    const bool original = cfg_.screen.original;
    float label = 0;
    switch (page_) {
        case MpPage::Menu:
            label = original ? 252.0f : 330.0f;
            break;
        case MpPage::Host:
            label = original && scope_ == MpScope::Coop ? 320.0f : r.x < 600 ? 190.0f : 330.0f;
            break;
        case MpPage::Join:
            label = 150.0f;
            break;
        case MpPage::Lobby:
            label = row.id == RowId::LobbyKick ? 270.0f : 170.0f;
            break;
    }
    if (original) {
        label = std::min(label, r.w * 0.51f);
        return {r.x + label, r.y + 3, r.w - label, r.h - 6};
    }
    return {r.x + 22 + label, r.y, r.w - 44 - label, r.h};
}

namespace {
bool selector(const Row& row) {
    return row.id != RowId::HostLevel &&
           (row.kind == RowKind::Choice || row.kind == RowKind::Number || row.kind == RowKind::Toggle);
}

Rect kickButton(const Rect& row, const Rect& control) {
    return {row.x, row.y, control.x - row.x - 12, row.h};
}
} // namespace

MpAction MultiplayerScreen::baseAction(MpActionKind k, const MpState& st) const {
    MpAction a;
    a.kind = k;
    a.setup = setup_;
    a.host = host_;
    a.host.mode = hostMode();
    const std::vector<LevelEntry> levels = groupLevels(st);
    if (!levels.empty())
        a.level = levels[static_cast<size_t>(wrapIdx(host_.level, static_cast<int>(levels.size())))].name;
    return a;
}

std::string* MultiplayerScreen::textTarget(RowId id) {
    switch (id) {
        case RowId::HostName:
            return &host_.serverName;
        case RowId::HostPassword:
            return &host_.password;
        case RowId::JoinNewAddress:
            return &newAddress_;
        case RowId::JoinPassword:
            return &joinPassword_;
        case RowId::MenuName:
            return &setup_.name;
        case RowId::LobbyChat:
            return &chatInput_;
        default:
            return nullptr;
    }
}

static size_t textLimit(RowId id) {
    switch (id) {
        case RowId::HostName:
            return kServerNameMax;
        case RowId::JoinNewAddress:
            return kAddrMax;
        case RowId::HostPassword:
        case RowId::JoinPassword:
            return kPasswordMax;
        case RowId::LobbyChat:
            return kChatMax;
        default:
            return kNameMax;
    }
}

void MultiplayerScreen::back(const MpState& st, MpFrameOutput& out) {
    out.sound = UiSound::Back;
    if (mapListMode_) {
        mapListMode_ = false;
        return;
    }
    if (editing_) {
        editing_ = false;
        if (addingServer_ && rowCount() > 0 && rows_[static_cast<size_t>(focus_)].id == RowId::JoinNewAddress)
            addingServer_ = false;
        return;
    }
    switch (page_) {
        case MpPage::Menu:
            out.actions.push_back(baseAction(MpActionKind::SaveProfile, st));
            out.wantsClose = true;
            out.actions.push_back(baseAction(MpActionKind::Close, st));
            break;
        case MpPage::Lobby:
            out.actions.push_back(baseAction(MpActionKind::Leave, st));
            setPage(MpPage::Menu, st);
            break;
        case MpPage::Host:
        case MpPage::Join:
            showInfo_ = false;
            addingServer_ = false;
            setPage(MpPage::Menu, st);
            break;
    }
}

void MultiplayerScreen::adjust(int i, int dir, const MpState& st, MpFrameOutput& out) {
    if (i < 0 || i >= rowCount() || dir == 0)
        return;
    const Row& r = rows_[static_cast<size_t>(i)];
    if (!r.enabled)
        return;
    static const int kFragSteps[] = {0, 5, 10, 15, 20, 25, 30, 40, 50, 60, 70, 80, 90, 100, 150, 200};
    static const int kTimeSteps[] = {0, 5, 10, 15, 20, 30, 45, 60};
    static const int kTeamSteps[] = {0, 2, 3, 4};
    const auto step = [&](const int* a, int n, int v) {
        int at = 0;
        for (int k = 0; k < n; ++k)
            if (a[k] == v)
                at = k;
        return a[std::clamp(at + dir, 0, n - 1)];
    };
    bool changed = true;
    switch (r.id) {
        case RowId::HostGroup: {
            const auto groups = hostGroups(st, !host_.coop && !st.arenas.empty());
            const auto current = std::find(groups.begin(), groups.end(), host_.levelGroup);
            const int index = current == groups.end() ? 0 : static_cast<int>(current - groups.begin());
            host_.levelGroup = groups[static_cast<size_t>(wrapIdx(index + dir, static_cast<int>(groups.size())))];
            host_.level = 0;
            levelScroll_ = 0;
            break;
        }
        case RowId::HostLevel:
            host_.level = wrapIdx(host_.level + dir, static_cast<int>(groupLevels(st).size()));
            break;
        case RowId::HostType:
            if (scope_ != MpScope::Any) // the scope fixes the type (Multiplayer: versus; campaign: Co-op)
                break;
            host_.coop = !host_.coop;
            host_.levelGroup = LevelGroup::All;
            host_.level = 0; // the map list changes (arenas vs campaign levels)
            levelScroll_ = 0;
            host_.mode = host_.coop         ? GameMode::Coop
                         : host_.teams >= 2 ? GameMode::TeamDeathmatch
                                            : GameMode::Deathmatch;
            break;
        case RowId::HostMode: {
            // Standard, then every custom mode the map can play (Left / Right cycle, wrapping around).
            const std::vector<const ModeEntry*> fits = modesForMap(st);
            int at = 0; // 0 = Standard
            for (size_t k = 0; k < fits.size(); ++k)
                if (fits[k]->id == host_.modeId)
                    at = static_cast<int>(k) + 1;
            at = wrapIdx(at + dir, static_cast<int>(fits.size()) + 1);
            if (at == 0) {
                host_.modeId.clear();
                host_.modeTeam = false;
            } else {
                host_.modeId = fits[static_cast<size_t>(at - 1)]->id;
                host_.modeTeam = fits[static_cast<size_t>(at - 1)]->teamBase;
            }
            break;
        }
        case RowId::HostMax:
            host_.maxPlayers = std::clamp(host_.maxPlayers + dir, kMinPlayers, kMaxPlayers);
            break;
        case RowId::HostFrag:
            host_.fragLimit = step(kFragSteps, 16, host_.fragLimit);
            break;
        case RowId::HostTime:
            host_.timeLimitMin = step(kTimeSteps, 8, host_.timeLimitMin);
            break;
        case RowId::HostTeams:
            host_.teams = step(kTeamSteps, 4, host_.teams);
            host_.mode = host_.coop         ? GameMode::Coop
                         : host_.teams >= 2 ? GameMode::TeamDeathmatch
                                            : GameMode::Deathmatch;
            break;
        case RowId::HostFriendly:
            host_.friendlyFire = !host_.friendlyFire;
            break;
        case RowId::MenuColour:
            setup_.colour = wrapIdx(setup_.colour + dir, static_cast<int>(colourNames().size()));
            break;
        case RowId::MenuDragonSkin:
            setup_.dragonSkin = wrapIdx(setup_.dragonSkin + dir, static_cast<int>(dragonSkinNames().size()));
            break;
        case RowId::MenuHumanSkin:
        case RowId::LobbyCharacter: {
            const std::vector<CharacterEntry> ok = allowedCharacters(st);
            const CharacterEntry cur = selectedCharacter(st);
            size_t at = 0;
            for (size_t k = 0; k < ok.size(); ++k)
                if (ok[k].classId == cur.classId)
                    at = k;
            const CharacterEntry& next =
                ok[static_cast<size_t>(wrapIdx(static_cast<int>(at) + dir, static_cast<int>(ok.size())))];
            setup_.character = next.classId;
            setup_.model = wrapIdx(static_cast<int>(at) + dir, static_cast<int>(ok.size()));
            MpAction a = baseAction(MpActionKind::SetCharacter, st);
            a.character = next.classId;
            out.actions.push_back(a);
            break;
        }
        case RowId::LobbyReady: {
            MpAction a = baseAction(MpActionKind::SetReady, st);
            a.flag = !st.selfReady;
            out.actions.push_back(a);
            break;
        }
        case RowId::LobbyKick:
            kickIdx_ += dir;
            break;
        default:
            changed = false;
    }
    if (changed) {
        out.sound = UiSound::Slider;
        const RowId id = r.id;
        buildRows(st);
        for (int k = 0; k < rowCount(); ++k)
            if (rows_[static_cast<size_t>(k)].id == id) {
                focus_ = k;
                break;
            }
    }
}

void MultiplayerScreen::activate(int i, const MpState& st, MpFrameOutput& out) {
    if (!navigable(i))
        return;
    const Row r = rows_[static_cast<size_t>(i)];
    out.sound = UiSound::Confirm;
    const auto joinEntry = [&](const JoinEntry& e) {
        MpAction a = baseAction(MpActionKind::JoinMatch, st);
        a.address = e.address;
        a.password = joinPassword_;
        out.actions.push_back(a);
        showInfo_ = false;
        setPage(MpPage::Lobby, st);
    };
    switch (r.id) {
        case RowId::MenuHost:
            out.actions.push_back(baseAction(MpActionKind::SaveProfile, st));
            setPage(MpPage::Host, st);
            return;
        case RowId::MenuJoin:
            out.actions.push_back(baseAction(MpActionKind::SaveProfile, st));
            setPage(MpPage::Join, st);
            out.actions.push_back(baseAction(MpActionKind::RefreshLan, st));
            return;
        case RowId::MenuBack:
        case RowId::HostBack:
        case RowId::JoinBack:
        case RowId::LobbyLeave:
            back(st, out);
            return;
        case RowId::HostStart:
            out.actions.push_back(baseAction(MpActionKind::HostMatch, st));
            setPage(MpPage::Lobby, st);
            return;
        case RowId::JoinRefresh:
            out.actions.push_back(baseAction(MpActionKind::RefreshLan, st));
            return;
        case RowId::JoinAdd:
            addingServer_ = true;
            buildRows(st);
            for (int k = 0; k < rowCount(); ++k)
                if (rows_[static_cast<size_t>(k)].id == RowId::JoinNewAddress)
                    focus_ = k;
            editing_ = true;
            return;
        case RowId::JoinInfo:
            showInfo_ = !showInfo_;
            return;
        case RowId::JoinServer:
            selectedServer_ = r.index;
            joinEntry(entries_[static_cast<size_t>(r.index)]); // the list row joins (double-click in OotF)
            return;
        case RowId::JoinConnect:
            if (!entries_.empty())
                joinEntry(entries_[static_cast<size_t>(
                    std::clamp(selectedServer_, 0, static_cast<int>(entries_.size()) - 1))]);
            return;
        case RowId::LobbyStart:
            out.actions.push_back(baseAction(MpActionKind::StartMatch, st));
            return;
        case RowId::LobbyKick: {
            int n = 0;
            for (const RosterRow& pl : st.roster) {
                if (pl.self)
                    continue;
                if (n++ == kickIdx_) {
                    MpAction a = baseAction(MpActionKind::KickPlayer, st);
                    a.player = pl.id;
                    out.actions.push_back(a);
                    break;
                }
            }
            return;
        }
        case RowId::HostLevel:
            mapListMode_ = !mapListMode_; // Select enters / leaves the list: Up / Down then step through the maps
            return;
        case RowId::LobbyReady:
            adjust(i, 1, st, out);
            out.sound = UiSound::Toggle;
            return;
        case RowId::HostName:
        case RowId::HostPassword:
        case RowId::JoinNewAddress:
        case RowId::JoinPassword:
        case RowId::MenuName:
        case RowId::LobbyChat:
            editing_ = true;
            return;
        default:
            adjust(i, 1, st, out);
            return;
    }
}

// Up / Down inside the server list moves through all servers, scrolling the visible window; false when the focus is not
// in the list or leaves it (then the ordinary row movement continues).
bool MultiplayerScreen::stepList(int dir, const MpState& st) {
    if (page_ == MpPage::Host && mapListMode_ && focus_ >= 0 && focus_ < rowCount() &&
        rows_[static_cast<size_t>(focus_)].id == RowId::HostLevel) {
        const int n = static_cast<int>(groupLevels(st).size());
        host_.level = std::clamp(host_.level + dir, 0, std::max(0, n - 1));
        buildRows(st);
        return true; // the list holds Up / Down until Select / Back leaves it
    }
    if (page_ != MpPage::Join || focus_ < 0 || focus_ >= rowCount())
        return false;
    const Row& f = rows_[static_cast<size_t>(focus_)];
    if (f.id != RowId::JoinServer)
        return false;
    const int target = f.index + dir, n = static_cast<int>(entries_.size());
    if (target < 0 || target >= n)
        return false;
    if (target < listScroll_)
        listScroll_ = target;
    if (target >= listScroll_ + kVisibleList)
        listScroll_ = target - kVisibleList + 1;
    selectedServer_ = target;
    buildRows(st);
    for (int i = 0; i < rowCount(); ++i)
        if (rows_[static_cast<size_t>(i)].id == RowId::JoinServer && rows_[static_cast<size_t>(i)].index == target)
            focus_ = i;
    return true;
}

void MultiplayerScreen::padEdit(UiKey k) {
    // Gamepad text entry: Up / Down change the last character, Right appends one, Left deletes one.
    std::string* t = textTarget(rows_[static_cast<size_t>(focus_)].id);
    if (!t)
        return;
    const std::string cs = kNameChars;
    const size_t lim = textLimit(rows_[static_cast<size_t>(focus_)].id);
    if (k == UiKey::Right) {
        if (t->size() < lim)
            t->push_back('A');
    } else if (k == UiKey::Left) {
        if (!t->empty())
            t->pop_back();
    } else if (!t->empty()) {
        const size_t at = cs.find(t->back());
        const int n = static_cast<int>(cs.size());
        const int cur = at == std::string::npos ? 0 : static_cast<int>(at);
        t->back() = cs[static_cast<size_t>(wrapIdx(cur + (k == UiKey::Up ? 1 : -1), n))];
    }
}

void MultiplayerScreen::typeChars(const UiInput& in, MpFrameOutput& out) {
    std::string* t = textTarget(rows_[static_cast<size_t>(focus_)].id);
    if (!t)
        return;
    const size_t lim = textLimit(rows_[static_cast<size_t>(focus_)].id);
    for (int i = 0; i < in.backspaces && !t->empty(); ++i)
        t->pop_back();
    for (char c : in.text)
        if (c >= 0x20 && c < 0x7f && t->size() < lim)
            t->push_back(c);
    (void)out;
}

MpFrameOutput MultiplayerScreen::frame(const MpState& st, const UiInput& in, const Viewport& vp) {
    MpFrameOutput out;
    if (!open_)
        return out;
    lf_ = computeFrame(vp);
    // State driven transitions: a rejected / dropped join returns from the lobby to the join page with the reason.
    if (page_ == MpPage::Lobby && st.conn != Conn::Offline && st.conn != Conn::Rejected)
        lobbyActive_ = true;
    if (page_ == MpPage::Lobby && st.conn == Conn::Connected && !lobbyFocused_) {
        lobbyFocused_ = true; // the lobby is up: start on Ready (clients and host alike)
        buildRows(st);
        for (int i = 0; i < rowCount(); ++i)
            if (rows_[static_cast<size_t>(i)].id == RowId::LobbyReady && rows_[static_cast<size_t>(i)].enabled)
                focus_ = i;
    }
    // Repair an obsolete saved character id, without replacing a valid choice on entering a lobby.
    if (page_ == MpPage::Lobby && st.conn == Conn::Connected && st.phase == MatchPhaseView::Lobby &&
        st.selfCharacter >= 0) {
        const CharacterEntry c = selectedCharacter(st);
        if (c.classId != st.selfCharacter && c.classId != autoChar_) {
            autoChar_ = c.classId;
            setup_.character = c.classId;
            MpAction a = baseAction(MpActionKind::SetCharacter, st);
            a.character = c.classId;
            out.actions.push_back(a);
        }
    }
    if (page_ == MpPage::Lobby && (st.conn == Conn::Rejected || (st.conn == Conn::Offline && lobbyActive_))) {
        if (st.conn == Conn::Rejected) // rejected / kicked / failed: the session thread stays until it is told to go
            out.actions.push_back(baseAction(MpActionKind::Leave, st));
        setPage(st.hosting ? MpPage::Host : MpPage::Join, st);
    }
    buildRows(st);

    // Pointer.
    hover_ = -1;
    ptrValid_ = in.pointerValid;
    ptrX_ = in.pointerX;
    ptrY_ = in.pointerY;
    bool consumed = false;
    if (in.pointerValid && in.leftClick && page_ == MpPage::Host && !editing_) {
        for (int m = 0; m < modeCards() && !consumed; ++m)
            if (lf_.map(hostCard(m, modeCards())).contains(in.pointerX, in.pointerY)) {
                consumed = true;
                if (selectMode(static_cast<GameMode>(m), st))
                    out.sound = UiSound::Slider;
            }
        const int hl = rowOf(RowId::HostLevel);
        if (!consumed && hl >= 0 && lf_.map(rows_[static_cast<size_t>(hl)].rect).contains(in.pointerX, in.pointerY)) {
            const Rect lr = rows_[static_cast<size_t>(hl)].rect;
            const float local = (in.pointerY - lf_.map({0, lr.y + 8, 0, 0}).y) / (lf_.scale * (62.0f - 4.0f));
            const int idx = levelScroll_ + static_cast<int>(std::floor(local));
            const int n = static_cast<int>(groupLevels(st).size());
            if (local >= 0 && idx >= 0 && idx < n) {
                host_.level = idx;
                focus_ = hl;
                out.sound = UiSound::Slider;
                buildRows(st);
            }
            consumed = true;
        }
    }
    if (in.pointerValid && !consumed)
        for (int i = rowCount() - 1; i >= 0; --i) {
            const Row& r = rows_[static_cast<size_t>(i)];
            if (r.kind != RowKind::Info && lf_.map(r.rect).contains(in.pointerX, in.pointerY)) {
                hover_ = i;
                if (in.pointerMoved && navigable(i) && !editing_)
                    focus_ = i;
                break;
            }
        }
    if (in.rightClick)
        back(st, out);
    else if (in.leftClick && !consumed) {
        if (hover_ >= 0 && navigable(hover_)) {
            if (editing_ && hover_ != focus_)
                editing_ = false;
            focus_ = hover_;
            // Only an explicit click on Kick may remove a player. The name and arrows select the target.
            const Row& row = rows_[static_cast<size_t>(hover_)];
            if ((cfg_.screen.original || row.id == RowId::LobbyKick) && selector(row)) {
                const Rect control = fieldControl(row);
                const Rect hit = lf_.map(control);
                if (row.id == RowId::LobbyKick && lf_.map(kickButton(row.rect, control)).contains(ptrX_, ptrY_))
                    activate(hover_, st, out);
                else if (hit.contains(ptrX_, ptrY_))
                    adjust(hover_, ptrX_ < hit.x + std::min(hit.w * 0.35f, hit.h * 1.5f) ? -1 : 1, st, out);
            } else
                activate(hover_, st, out);
        } else if (editing_)
            editing_ = false;
    }
    std::vector<UiKey> keys = in.keys;
    if (in.wheel != 0 && !editing_)
        keys.push_back(in.wheel > 0 ? UiKey::Up : UiKey::Down);

    if (editing_) {
        typeChars(in, out);
        for (UiKey k : keys) {
            if (k == UiKey::Confirm || k == UiKey::Back || k == UiKey::Close) {
                const bool commit = k == UiKey::Confirm;
                editing_ = false;
                if (commit && rows_[static_cast<size_t>(focus_)].id == RowId::LobbyChat) {
                    if (!chatInput_.empty()) {
                        MpAction a = baseAction(MpActionKind::SendChat, st);
                        a.text = chatInput_;
                        out.actions.push_back(a);
                        chatInput_.clear();
                    }
                }
                if (addingServer_ && rows_[static_cast<size_t>(focus_)].id == RowId::JoinNewAddress) {
                    // Add Server: OK keeps the address (once), Cancel drops it.
                    if (commit && !newAddress_.empty() &&
                        std::find(custom_.begin(), custom_.end(), newAddress_) == custom_.end())
                        custom_.push_back(newAddress_);
                    addingServer_ = false;
                }
                out.sound = UiSound::Confirm;
                break;
            }
            if (in.device == InputDevice::Gamepad)
                padEdit(k);
        }
    } else {
        for (UiKey k : keys) {
            switch (k) {
                case UiKey::Up:
                    if (!stepList(-1, st))
                        moveFocus(-1);
                    out.sound = UiSound::Move;
                    break;
                case UiKey::Down:
                    if (!stepList(1, st))
                        moveFocus(1);
                    out.sound = UiSound::Move;
                    break;
                case UiKey::Left:
                    adjust(focus_, -1, st, out);
                    break;
                case UiKey::Right:
                    adjust(focus_, 1, st, out);
                    break;
                case UiKey::Confirm:
                    activate(focus_, st, out);
                    break;
                case UiKey::Back:
                case UiKey::Close:
                    back(st, out);
                    break;
                default:
                    break;
            }
            if (!open_ || out.wantsClose)
                break;
        }
    }
    buildRows(st);
    ensureFocus();
    out.wantsText = editing_;

    std::vector<Hint> hints;
    const bool onMapRow = page_ == MpPage::Host && focus_ >= 0 && focus_ < rowCount() &&
                          rows_[static_cast<size_t>(focus_)].id == RowId::HostLevel;
    hints.push_back({Prompt::Confirm,
                     editing_ || mapListMode_ ? tr("Done") : (onMapRow ? tr("Browse maps") : tr("Select")),
                     navigable(focus_)});
    hints.push_back({Prompt::Back, editing_ || mapListMode_ ? tr("Done") : tr("Back")});
    draw(st, out.draw, hints);
    return out;
}

// ---- big two-pane pages (design canvas 1920 x 1080) ----

namespace {

constexpr float kM = 80;                      // outer margin
constexpr float kTop = 150;                   // first content y (under the title rule)
constexpr float kBottom = 990;                // last content y (above the footer hints)
constexpr float kCardTop = 140, kCardH = 124; // Host: game mode cards
constexpr float kHostY0 = 288;                // Host: first field row
constexpr float kJoinRowY = 196, kJoinRowStep = 62, kJoinRowH = 56;
constexpr float kListPad = 8, kListItemH = 62;

Rect hostCard(int i, int count) {
    const float gap = 14, w = (kDesignW - 2 * kM + gap) / static_cast<float>(count) - gap;
    return {kM + static_cast<float>(i) * (w + gap), kCardTop, w, kCardH};
}
Rect menuPreview() {
    return {1020, kTop, 820, kBottom - kTop};
}
Rect hostPreview() {
    return {1220, kHostY0, 620, kBottom - kHostY0};
}
Rect joinPreview() {
    return {1280, kTop, 560, kBottom - kTop};
}
Rect lobbyPreview() {
    return {1140, kTop, 700, 330};
}

Color teamRgba(int team) {
    static const Color c[] = {rgba(206, 70, 40), rgba(70, 130, 220), rgba(76, 170, 90), rgba(210, 190, 230)};
    return c[team & 3];
}
const char* teamName(int team) {
    static const char* const n[] = {"Fire", "Water", "Earth", "Air"};
    return n[team & 3];
}
// A custom mode's team names / colours (team_names, team_colors) where it set them, else the built-in ones.
std::string teamName(const std::string (&names)[4], int team) {
    return names[team & 3].empty() ? std::string(teamName(team)) : names[team & 3];
}
Color teamRgba(const int (&colors)[4], int team) {
    const int v = colors[team & 3];
    return v < 0 ? teamRgba(team)
                 : rgba(static_cast<uint8_t>((v >> 16) & 255), static_cast<uint8_t>((v >> 8) & 255),
                        static_cast<uint8_t>(v & 255));
}

void pxLine(DrawList& d, const detail::Paint& p, float x0, float y0, float x1, float y1, Color c, float thick) {
    const Rect a = p.map({x0, y0, 0, 0}), b = p.map({x1, y1, 0, 0});
    d.line({a.x, a.y}, {b.x, b.y}, c, p.px(thick));
}

uint32_t fnv(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

Color mix(Color a, Color b, float t) {
    const auto ch = [&](int sh) {
        const float x = static_cast<float>((a >> sh) & 255), y = static_cast<float>((b >> sh) & 255);
        return static_cast<uint32_t>(std::clamp(x + (y - x) * t, 0.0f, 255.0f));
    };
    return (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

// A generated overhead sketch of a map: layered ridgelines in a biome tint chosen from the map's name, with the spawn
// points marked. It is the stand-in for the map's real picture (ImageKind::LevelPreview), drawn underneath it; nothing
// from the disc is stored.
void drawMapArt(DrawList& d, const detail::Paint& p, const Rect& r, const std::string& name, int spawns, double now) {
    const Theme& th = p.th();
    uint32_t h = fnv(name);
    const auto rnd = [&h]() {
        h ^= h << 13;
        h ^= h >> 17;
        h ^= h << 5;
        return static_cast<float>(h & 0xffffff) / 16777216.0f;
    };
    static const Color kFar[] = {rgba(122, 142, 108), rgba(176, 150, 106), rgba(134, 158, 188), rgba(170, 98, 62),
                                 rgba(112, 100, 138)};
    static const Color kNear[] = {rgba(20, 34, 22), rgba(46, 30, 16), rgba(18, 28, 44), rgba(40, 14, 10),
                                  rgba(22, 16, 34)};
    const unsigned biome = fnv(name) % 5;
    const Rect px = p.map(r);
    d.gradient(px, mix(kFar[biome], rgba(255, 244, 220), 0.35f), mix(kFar[biome], kNear[biome], 0.5f));
    d.pushClip(px);
    const int layers = 8;
    const float step = 5;
    for (int l = 0; l < layers; ++l) {
        const float t = static_cast<float>(l) / static_cast<float>(layers - 1);
        const float a1 = 14 + rnd() * 30, f1 = 0.006f + rnd() * 0.01f, p1 = rnd() * 6.28f;
        const float a2 = 5 + rnd() * 12, f2 = 0.02f + rnd() * 0.03f, p2 = rnd() * 6.28f;
        const float baseY = r.y + r.h * (0.22f + 0.1f * static_cast<float>(l));
        const Color fill = mix(kFar[biome], kNear[biome], 0.15f + 0.8f * t);
        const Color edge = mix(fill, rgba(255, 240, 200), 0.28f);
        float py = 0;
        for (float x = 0; x < r.w; x += step) {
            const float y = baseY + a1 * std::sin(f1 * x * 2.0f + p1) + a2 * std::sin(f2 * x + p2);
            d.rect(p.map({r.x + x, y, step + 0.6f, r.bottom() - y}), fill);
            if (x > 0)
                pxLine(d, p, r.x + x - step, py, r.x + x, y, edge, 1.5f);
            py = y;
        }
    }
    for (float gx = 0; gx <= r.w; gx += 62)
        pxLine(d, p, r.x + gx, r.y, r.x + gx, r.bottom(), rgba(255, 255, 255, 14), 1);
    for (float gy = 0; gy <= r.h; gy += 62)
        pxLine(d, p, r.x, r.y + gy, r.right(), r.y + gy, rgba(255, 255, 255, 14), 1);
    const int n = std::clamp(spawns > 0 ? spawns : 6, 2, 16);
    for (int k = 0; k < n; ++k) {
        const float sx = r.x + 40 + rnd() * (r.w - 80), sy = r.y + r.h * 0.35f + rnd() * (r.h * 0.55f - 20);
        const float pulse = 1.0f + 0.15f * static_cast<float>(std::sin(now * 2.0 + k));
        const float rad = 7 * pulse;
        d.rect(p.map({sx - 3, sy - 3, 6, 6}), th.gilt, 3 * p.lf().scale);
        d.outline(p.map({sx - rad, sy - rad, rad * 2, rad * 2}), withAlpha(th.gilt, 200), 1.5f, rad * p.lf().scale);
    }
    d.popClip();
    d.rect({px.x, px.bottom() - p.px(30), px.w, p.px(30)}, rgba(0, 0, 0, 120));
}

// Frame, picture and caption of a map preview.
void drawMapCard(DrawList& d, const detail::Paint& p, const Rect& r, const LevelEntry& e, double now) {
    const Theme& th = p.th();
    drawMapArt(d, p, r, e.name.empty() ? std::string("none") : e.name, e.spawns, now);
    if (e.previewId)
        d.image(p.map(r), ImageRef{ImageKind::LevelPreview, e.previewId});
    d.outline(p.map(r), th.gilt, 2.0f);
    d.outline(p.map(r.inset(-4)), withAlpha(th.brassDim, 220), 1.5f);
    p.label(d, {r.x + 14, r.bottom() - 30, r.w - 28, 30}, tr(e.previewId ? "MAP PREVIEW" : "OVERHEAD SKETCH"),
            withAlpha(th.ivory, 220), TextAlign::Left, 14);
}

// Only show the actual disc model. Missing art must not masquerade as the selected character.
void drawCharacter(DrawList& d, const detail::Paint& p, const Rect& r, const CharacterEntry& ch, double now) {
    if (!ch.previewReady) {
        p.text(d, r, tr("Character preview unavailable"), FontRole::Small, p.th().textMuted, TextAlign::Center, 20);
        return;
    }
    (void)now;
    d.image(p.map(r), ImageRef{ImageKind::CharacterModel, static_cast<uint32_t>(ch.classId & 0xffff)});
}

} // namespace

int MultiplayerScreen::modeCards() const {
    if (cfg_.screen.original && scope_ != MpScope::Any)
        return scope_ == MpScope::Coop ? 0 : static_cast<int>(GameMode::Coop);
    return static_cast<int>(GameMode::Count);
}

void MultiplayerScreen::draw(const MpState& st, DrawList& d, const std::vector<Hint>& hints) const {
    const ScreenConfig& sc = cfg_.screen;
    const detail::Paint p(lf_, sc);
    const Theme& th = sc.theme;
    const bool original = sc.original;
    const bool campaign = original && scope_ == MpScope::Coop;
    const bool profile = original && page_ == MpPage::Menu;
    const FontRole heading = original ? FontRole::Game : FontRole::Title;
    const PanelStyle pane = original ? PanelStyle::Inset : PanelStyle::Main;
    const Rect view{lf_.view.x, lf_.view.y, lf_.view.w, lf_.view.h};
    d.rect(view, withAlpha(th.backdropEdge, 215));
    if (original) {
        d.panel(p.map(profile ? Rect{222, 74, 1476, 920} : Rect{34, 12, 1852, 1056}), PanelStyle::OriginalWindow);
    } else
        d.gradient(view, withAlpha(th.panelRaised, 70), withAlpha(rgba(60, 14, 8), 90));

    // Header: page title, the status / error line, the gilded rule with the crest.
    const std::string scope = tr(campaign ? "Co-op" : "Multiplayer");
    const std::string title = page_ == MpPage::Menu   ? scope
                              : page_ == MpPage::Host ? tr("Host Game")
                              : page_ == MpPage::Join ? tr("Join Game")
                                                      : tr("Lobby");
    if (original) {
        p.plateButton(d, profile ? Rect{262, 112, 620, 76} : Rect{kM, 42, 690, 68},
                      profile ? title : scope + "  /  " + title);
        p.rule(d, profile ? 262.0f : kM, profile ? 202.0f : 120.0f, profile ? 1396.0f : 1760.0f);
    } else
        p.text(d, {kM, 30, 900, 84}, title, FontRole::Title, th.heading, TextAlign::Left, 64);
    {
        const std::string msg =
            !st.available
                ? (st.unavailableWhy.empty() ? tr("Networking is not available in this build.") : st.unavailableWhy)
                : (page_ != MpPage::Lobby ? st.message : std::string());
        const Rect status = profile ? Rect{914, 114, 728, 72} : Rect{980, 50, kDesignW - kM - 980, 44};
        if (!msg.empty())
            p.text(d, status, msg, FontRole::Body, th.bad, TextAlign::Right, 26);
        else if (profile)
            p.fittedText(
                d, status,
                tr(campaign ? "Fight through the campaign together." : "Host or join a match over the network."),
                FontRole::Body, th.textMuted, TextAlign::Right, 25);
    }
    if (!original)
        p.ornateRule(d, p.map({kM, 0, 0, 0}).x, p.map({kDesignW - kM, 0, 0, 0}).x, p.map({0, 122, 0, 0}).y, true);

    // ---- shared row painters ----
    const auto field = [&](int i, float size) {
        const Row& r = rows_[static_cast<size_t>(i)];
        const bool foc = i == focus_, hov = i == hover_ && r.enabled;
        const bool kick = r.id == RowId::LobbyKick;
        const Rect control = fieldControl(r);
        if (!original) {
            d.panel(p.map(kick ? control : r.rect), PanelStyle::Card,
                    !r.enabled ? withAlpha(th.panel, 120) : (hov ? th.panelRaised : th.panel));
            if (foc)
                p.focus(d, p.map(kick ? control : r.rect));
        }
        const Color lc = !r.enabled ? th.textDisabled : (foc ? th.heading : th.text);
        if (kick) {
            const Rect action = kickButton(r.rect, control);
            const bool hot = hov && p.map(action).contains(ptrX_, ptrY_);
            p.button(d, action, r.label, foc && (!hov || hot), hot, r.enabled, TextAlign::Center);
        } else if (original) {
            p.fittedText(d, {r.rect.x, r.rect.y, control.x - r.rect.x - 6, r.rect.h}, r.label, FontRole::Body, lc,
                         TextAlign::Left, size);
        } else
            p.text(d, {r.rect.x + 22, r.rect.y, control.x - r.rect.x - 22, r.rect.h}, r.label, FontRole::Body, lc,
                   TextAlign::Left, size);
        std::string v = r.value;
        if (r.kind == RowKind::Text && foc && editing_)
            v += (static_cast<long long>(st.now * 2) & 1) ? "_" : " ";
        if (!original && !kick && foc && !editing_ && r.enabled && r.kind != RowKind::Text)
            v = "<  " + v + "  >";
        const bool selecting = foc && (!kick || (hov && p.map(control).contains(ptrX_, ptrY_)));
        Rect vr = original ? p.plate(d, control, selecting, r.enabled) : control;
        if ((original || kick) && r.enabled && selector(r)) {
            const float side = control.h * 0.51f;
            for (uint32_t k : {0u, 1u}) {
                const float x = k == 0 ? control.x + control.h * 0.75f : control.right() - control.h * 0.75f;
                const Rect arrow{x - side * 0.5f, control.cy() - side * 0.5f, side, side};
                d.image(p.map(arrow), {ImageKind::SkinArrow, k}, rgba(255, 222, 145));
            }
            if (!original)
                vr = {control.x + control.h, control.y, control.w - 2 * control.h, control.h};
        }
        if (r.id == RowId::MenuColour) {
            const Rect sw = original ? Rect{vr.right() - 44, vr.cy() - 12, 40, 24}
                                     : Rect{vr.right() - 56, r.rect.y + 10, 56, r.rect.h - 20};
            d.rect(p.map(sw), colourRgba(setup_.colour), 6);
            d.outline(p.map(sw), th.gilt, 2.0f, 6);
            vr.w -= original ? 54 : 74;
        }
        if (original || kick) {
            const Color ink = r.enabled ? (foc || hov ? rgba(255, 244, 190) : th.text) : th.textMuted;
            p.text(d, vr, v, FontRole::Body, ink, TextAlign::Center, size);
            return;
        }
        const bool placeholder = r.value.find("coming") != std::string::npos ||
                                 r.value.find("gone") != std::string::npos ||
                                 r.value.find("закрыт") != std::string::npos;
        p.text(d, vr, v, FontRole::Body,
               !r.enabled        ? th.textDisabled
               : editing_ && foc ? th.ember
               : placeholder     ? th.textMuted
                                 : (foc ? th.heading : th.brass),
               TextAlign::Right, size);
    };
    const auto button = [&](int i, float size) {
        const Row& r = rows_[static_cast<size_t>(i)];
        const bool foc = i == focus_, hov = i == hover_ && r.enabled;
        if (original)
            return p.plateButton(d, r.rect, r.label, foc, r.enabled, size);
        d.panel(p.map(r.rect), PanelStyle::Card,
                !r.enabled ? withAlpha(th.panel, 120) : (hov ? th.panelRaised : th.panel));
        if (foc)
            p.focus(d, p.map(r.rect));
        p.text(d, r.rect, r.label, FontRole::Heading, !r.enabled ? th.textDisabled : (foc ? th.heading : th.text),
               TextAlign::Center, size);
    };
    const auto lineWrapped = [&](const Rect& box, const std::string& text, FontRole f, float size, Color c,
                                 int maxLines, float lineH) {
        const std::vector<std::string> ls = p.wrap(text, box.w, f, size);
        float y = box.y;
        for (size_t k = 0; k < ls.size() && static_cast<int>(k) < maxLines; ++k, y += lineH)
            p.text(d, {box.x, y, box.w, lineH}, ls[k], f, c, TextAlign::Left, size);
    };
    const auto findMap = [&](const std::string& name) {
        LevelEntry e;
        for (const std::vector<LevelEntry>* src : {&st.arenas, &st.levels})
            for (const LevelEntry& x : *src)
                if (x.name == name)
                    return x;
        if (st.levels.empty())
            for (const LevelEntry& x : vanillaLevels())
                if (x.name == name)
                    return x;
        e.name = name;
        e.title = levelName(name);
        return e;
    };
    const auto modeList = [&](const LevelEntry& e) {
        std::string s;
        for (int m = 0; m < static_cast<int>(GameMode::Count); ++m) {
            const GameMode gm = static_cast<GameMode>(m);
            if (!e.supports(gm))
                continue;
            s += (s.empty() ? "" : ", ") + tr(modeName(gm));
        }
        for (const ModeEntry& m : st.modes) // the custom game modes this map can play
            if (std::find(e.modeIds.begin(), e.modeIds.end(), m.id) != e.modeIds.end())
                s += (s.empty() ? "" : ", ") + m.name;
        return s.empty() ? std::string("-") : s;
    };
    const auto statLine = [&](float x, float y, float w, const std::string& k, const std::string& v, Color vc) {
        p.label(d, {x, y, 180, 32}, k, th.brass, TextAlign::Left, 15);
        p.text(d, {x + 190, y, w - 190, 32}, v, FontRole::Body, vc, TextAlign::Left, 22);
    };

    switch (page_) {
        case MpPage::Menu: {
            // Left: the form and the buttons; right: the character preview.
            if (original) {
                d.panel(p.map({262, 220, 740, 634}), pane, rgba(23, 17, 12));
                p.rule(d, 294, 570, 676);
                p.rule(d, 262, 872, 1396);
            }
            for (int i = 0; i < rowCount(); ++i) {
                const Row& r = rows_[static_cast<size_t>(i)];
                if (r.id == RowId::MenuHost || r.id == RowId::MenuJoin || r.id == RowId::MenuBack)
                    button(i, 34);
                else
                    field(i, 26);
            }
            const Rect pv = original ? Rect{1022, 220, 636, 634} : menuPreview();
            d.panel(p.map(pv), pane, withAlpha(th.panel, 226));
            const Rect stage = original ? Rect{pv.x + 24, pv.y + 64, pv.w - 48, pv.h - 196}
                                        : Rect{pv.x + 40, pv.y + 70, pv.w - 80, pv.h - 250};
            d.gradient(p.map(stage), mix(colourRgba(setup_.colour), rgba(0, 0, 0), 0.72f), rgba(10, 6, 4));
            d.outline(p.map(stage), th.brassDim, 2.0f);
            const CharacterEntry ch = selectedCharacter(st);
            drawCharacter(d, p, stage.inset(12), ch, st.now);
            p.label(d, {pv.x + 40, pv.y + 22, pv.w - 80, 34}, tr("YOUR CHARACTER"), th.brass, TextAlign::Left, 18);
            const std::string nm = setup_.name.empty() ? tr("Rynn") : setup_.name;
            if (original) {
                p.text(d, {pv.x + 24, stage.bottom() + 8, pv.w - 48, 64}, nm, heading, th.heading, TextAlign::Center,
                       44);
                p.text(d, {pv.x + 24, stage.bottom() + 72, pv.w - 48, 36},
                       tr(ch.name) + "   /   " + tr(colourNames()[static_cast<size_t>(wrapIdx(setup_.colour, 8))]),
                       FontRole::Body, th.textMuted, TextAlign::Center, 24);
                break;
            }
            p.text(d, {pv.x + 40, pv.bottom() - 170, pv.w - 280, 64}, nm, FontRole::Title, th.heading, TextAlign::Left,
                   54);
            p.text(d, {pv.x + 40, pv.bottom() - 104, pv.w - 280, 40},
                   tr(ch.name) + "   " + tr(colourNames()[static_cast<size_t>(wrapIdx(setup_.colour, 8))]),
                   FontRole::Body, th.textMuted, TextAlign::Left, 26);
            // Dragon skin chip.
            const Rect dc{pv.right() - 220, pv.bottom() - 170, 180, 110};
            d.panel(p.map(dc), PanelStyle::Inset, withAlpha(th.inset, 220));
            p.label(d, {dc.x + 6, dc.y + 16, dc.w - 12, 30}, tr("DRAGON"), th.brass, TextAlign::Center, 14);
            p.text(d, {dc.x + 6, dc.y + 76, dc.w - 12, 30}, tr("Arokh"), FontRole::Small, th.text, TextAlign::Center,
                   20);
            break;
        }
        case MpPage::Host: {
            // Mode cards across the top.
            static const char* const kDesc[] = {"Free for all. Most kills wins.", "The team with the most kills wins.",
                                                "Fight on dragonback.", "Claim the Soul Crystal to ride the dragon.",
                                                "Fight through the campaign together."};
            for (int m = 0; m < modeCards(); ++m) {
                const GameMode gm = static_cast<GameMode>(m);
                if (scope_ == MpScope::Versus && gm == GameMode::Coop)
                    continue; // co-op is played from New Game, not from the Multiplayer menu
                const Rect c = hostCard(m, modeCards());
                const LevelGroup group = dragonGroup(gm);
                const bool sel = group != LevelGroup::All ? group == host_.levelGroup
                                                          : gm == hostMode() && !*dragonModeName(host_.levelGroup);
                const bool ok = canSelectMode(gm, st, scope_);
                const bool hov = ptrValid_ && p.map(c).contains(ptrX_, ptrY_);
                if (original) {
                    p.plateButton(d, {c.x, c.y, c.w, 62}, tr(modeName(gm)), sel || hov, ok, 28);
                    const std::string desc = ok ? tr(kDesc[m]) : tr("No compatible maps");
                    p.fittedText(d, {c.x + 8, c.y + 64, c.w - 16, 44}, desc, FontRole::Body,
                                 ok ? th.textMuted : th.textDisabled, TextAlign::Center, 21);
                    continue;
                }
                d.panel(p.map(c), PanelStyle::Card,
                        !ok ? withAlpha(th.panel, 120) : (sel || hov ? th.panelRaised : th.panel));
                if (sel)
                    d.outline(p.map(c), th.gilt, 3.0f, 4);
                const float ix = c.x + 50, iy = c.y + c.h * 0.5f;
                const Color ic = !ok ? th.textDisabled : (sel ? th.heading : th.brass);
                switch (gm) {
                    case GameMode::Deathmatch:
                        pxLine(d, p, ix - 24, iy + 24, ix + 24, iy - 24, ic, 5);
                        pxLine(d, p, ix + 24, iy + 24, ix - 24, iy - 24, ic, 5);
                        break;
                    case GameMode::TeamDeathmatch:
                    case GameMode::Coop:
                        d.outline(p.map({ix - 30, iy - 18, 36, 36}), ic, 4.0f, 18 * lf_.scale);
                        d.outline(p.map({ix - 6, iy - 18, 36, 36}), ic, 4.0f, 18 * lf_.scale);
                        break;
                    case GameMode::DragonsDuel:
                        for (int k = -2; k <= 2; ++k)
                            pxLine(d, p, ix, iy + 18, ix + static_cast<float>(k) * 14, iy - 26, ic, 4);
                        break;
                    default:
                        pxLine(d, p, ix, iy - 28, ix + 22, iy, ic, 4);
                        pxLine(d, p, ix + 22, iy, ix, iy + 28, ic, 4);
                        pxLine(d, p, ix, iy + 28, ix - 22, iy, ic, 4);
                        pxLine(d, p, ix - 22, iy, ix, iy - 28, ic, 4);
                        break;
                }
                p.text(d, {c.x + 96, c.y + 14, c.w - 108, 44}, tr(modeName(gm)), FontRole::Heading,
                       !ok ? th.textDisabled : (sel ? th.heading : th.text), TextAlign::Left, 24);
                if (ok)
                    lineWrapped({c.x + 96, c.y + 58, c.w - 108, 24}, tr(kDesc[m]), FontRole::Small, 18, th.textMuted, 2,
                                24);
                else
                    p.text(d, {c.x + 96, c.y + 62, c.w - 108, 26},
                           group != LevelGroup::All && scopeAllows(scope_, gm) ? tr("No compatible maps")
                                                                               : tr("Unavailable"),
                           FontRole::Small, th.textDisabled, TextAlign::Left, 20);
            }
            // Fields.
            if (original) {
                if (campaign) {
                    d.panel(p.map({80, 144, 836, 844}), pane, rgba(23, 17, 12));
                    d.panel(p.map({936, 144, 904, 844}), pane, rgba(23, 17, 12));
                    p.rule(d, 102, 430, 790);
                } else {
                    p.rule(d, kM, 260, 1760);
                    d.panel(p.map({630, 278, 580, 552}), pane, rgba(23, 17, 12));
                }
            }
            for (int i = 0; i < rowCount(); ++i) {
                const Row& r = rows_[static_cast<size_t>(i)];
                if (r.id == RowId::HostLevel)
                    continue;
                if (r.id == RowId::HostStart || r.id == RowId::HostBack)
                    button(i, 30);
                else
                    field(i, campaign ? 25.0f : 22.0f);
            }
            // Map list.
            const std::vector<LevelEntry> lv = groupLevels(st);
            const int n = static_cast<int>(lv.size());
            const int hi = rowOf(RowId::HostLevel);
            const Rect lr = rows_[static_cast<size_t>(hi)].rect;
            const bool lfoc = hi >= 0 && hi == focus_;
            d.panel(p.map(lr), PanelStyle::Inset, withAlpha(th.inset, 215));
            if (lfoc)
                p.focus(d, p.map(lr));
            if (lfoc && mapListMode_)
                d.outline(p.map(lr), th.select, 4.0f, 6);
            const int cur = n ? wrapIdx(host_.level, n) : 0;
            for (int i = levelScroll_; i < std::min(n, levelScroll_ + kVisibleMaps); ++i) {
                const Rect ir{lr.x + kListPad,
                              lr.y + kListPad + static_cast<float>(i - levelScroll_) * (kListItemH - 4),
                              lr.w - 2 * kListPad - 14, kListItemH - 8};
                const LevelEntry& e = lv[static_cast<size_t>(i)];
                const bool sel = i == cur;
                d.panel(p.map(ir), sel ? PanelStyle::Card : PanelStyle::Inset,
                        sel ? th.panelRaised : withAlpha(th.inset, 150));
                if (sel)
                    d.outline(p.map(ir), lfoc ? th.select : th.gilt, 2.0f, 4);
                const bool supp = e.supports(hostMode(), host_.modeId);
                // The adjacent preview already gives the map's capacity and author. Leave room for longer titles.
                p.text(d, {ir.x + 16, ir.y, ir.w - (original || e.game.empty() ? 140 : 270), ir.h}, e.title,
                       FontRole::Body, !supp ? th.textDisabled : (sel ? th.heading : th.text), TextAlign::Left,
                       campaign ? 26.0f : 24.0f);
                if (original && !e.game.empty()) {
                    p.label(d, {ir.right() - 126, ir.y, 114, ir.h}, e.game, th.brass, TextAlign::Right, 18);
                    continue;
                }
                if (!e.game.empty()) // which game the map comes from
                    p.label(d, {ir.right() - 250, ir.y, 110, ir.h}, e.game, th.brass, TextAlign::Right, 14);
                if (e.custom)
                    p.label(d, {ir.right() - 120, ir.y, 108, ir.h}, tr("CUSTOM"), th.ember, TextAlign::Right, 14);
                else if (e.maxPlayers > 0)
                    p.text(d, {ir.right() - 100, ir.y, 88, ir.h}, std::to_string(e.maxPlayers) + tr(" max"),
                           FontRole::Small, th.textMuted, TextAlign::Right, 18);
            }
            if (n > kVisibleMaps) { // scroll bar
                const float bh = (lr.h - 16) * static_cast<float>(kVisibleMaps) / static_cast<float>(n);
                const float by = lr.y + 8 +
                                 (lr.h - 16 - bh) * static_cast<float>(levelScroll_) /
                                     static_cast<float>(std::max(1, n - kVisibleMaps));
                d.rect(p.map({lr.right() - 14, by, 6, bh}), withAlpha(th.gilt, 200), 3);
            }
            if (n == 0)
                p.text(d, lr, tr("No maps"), FontRole::Body, th.textMuted, TextAlign::Center, 26);
            // Rules summary under the settings column.
            {
                std::string rules;
                const ModeEntry* chosen = nullptr;
                for (const ModeEntry* m : modesForMap(st))
                    if (m->id == host_.modeId)
                        chosen = m;
                if (host_.coop)
                    rules = tr("Co-op campaign for up to ") + std::to_string(host_.maxPlayers) + tr(" players.");
                else if (chosen && !chosen->summary.empty()) // a custom mode: its description, then its rules
                    rules = (chosen->description.empty() ? std::string() : chosen->description + " ") + chosen->summary;
                else
                    rules = tr("First to ") +
                            (host_.fragLimit > 0
                                 ? std::to_string(host_.fragLimit) + tr(host_.modeId.empty() ? " kills" : " points")
                                 : tr("no limit")) +
                            (host_.timeLimitMin > 0 ? tr(" or ") + std::to_string(host_.timeLimitMin) + tr(" minutes")
                                                    : std::string()) +
                            (host_.teams >= 2 ? ", " + std::to_string(host_.teams) + tr(" teams.") : ".");
                if (campaign)
                    p.text(d, {956, 830, 860, 42}, rules, FontRole::Body, th.brass, TextAlign::Left, 25);
                else
                    lineWrapped(original ? Rect{652, 726, 536, 28} : Rect{640, 774, 560, 28}, rules, FontRole::Body,
                                chosen ? 20.0f : 22.0f, th.textMuted, chosen ? 4 : 2, chosen ? 25.0f : 30.0f);
            }
            // Preview pane.
            const LevelEntry me = hostMap(st);
            const Rect pv = campaign ? Rect{956, 164, 860, 484} : hostPreview();
            drawMapCard(d, p, {pv.x, pv.y, pv.w, campaign ? pv.h : 349}, me, st.now);
            if (campaign) {
                p.text(d, {pv.x, pv.bottom() + 10, pv.w, 58}, me.title, heading, th.heading, TextAlign::Left, 40);
                lineWrapped({pv.x, pv.bottom() + 74, pv.w, 32},
                            me.description.empty() ? tr("A campaign level, played together.") : me.description,
                            FontRole::Body, 24, th.text, 3, 32);
                if (!me.name.empty() && !me.supports(hostMode(), host_.modeId))
                    p.text(d, {pv.x, 830, pv.w, 42}, tr("This map does not support ") + tr(modeName(hostMode())) + ".",
                           FontRole::Body, th.bad, TextAlign::Right, 22);
                break;
            }
            if (!me.name.empty()) {
                p.text(d, {pv.x, pv.y + 362, pv.w, 50}, me.title, heading, th.heading, TextAlign::Left, 38);
                const std::string desc = !me.description.empty() ? me.description
                                         : host_.coop            ? tr("A campaign level, played together.")
                                         : me.arena              ? tr("A multiplayer arena.")
                                                    : tr("A campaign level used as a deathmatch map until dedicated "
                                                         "arenas are available.");
                lineWrapped({pv.x, pv.y + 414, pv.w, 28}, desc, FontRole::Small, 21, th.textMuted, 3, 28);
                statLine(pv.x, pv.y + 506, pv.w, tr("PLAYERS"),
                         me.maxPlayers > 0 ? tr("up to ") + std::to_string(std::min(me.maxPlayers, host_.maxPlayers)) +
                                                 tr(" (map supports ") + std::to_string(me.maxPlayers) + ")"
                                           : tr("up to ") + std::to_string(host_.maxPlayers),
                         th.text);
                statLine(pv.x, pv.y + 540, pv.w, tr("MODES"), modeList(me), th.text);
                statLine(pv.x, pv.y + 574, pv.w, tr("SPAWNS"),
                         me.spawns > 0 ? std::to_string(me.spawns) : std::string("-"), th.text);
                if (!me.game.empty() && !me.custom)
                    statLine(pv.x, pv.y + 608, pv.w, tr("GAME"), me.game, th.brass);
                if (me.custom)
                    statLine(pv.x, pv.y + 608, pv.w, tr("FROM"),
                             (me.author.empty() ? tr("mod pack") : me.author) +
                                 (me.game.empty() ? std::string() : "  (" + me.game + ")"),
                             th.ember);
                if (host_.teams > host_.maxPlayers || (me.maxPlayers > 0 && host_.teams > me.maxPlayers))
                    p.text(d, {pv.x, pv.y + 646, pv.w, 34}, tr("Each team needs a player slot."), FontRole::Body,
                           th.bad, TextAlign::Left, 22);
                else if (!me.supports(hostMode(), host_.modeId))
                    p.text(d, {pv.x, pv.y + 646, pv.w, 34},
                           tr("This map does not support ") + tr(modeName(hostMode())) + ".", FontRole::Body, th.bad,
                           TextAlign::Left, 22);
            }
            break;
        }
        case MpPage::Join: {
            d.panel(p.map({kM - 10, kTop - 6, 1180, 560}), pane, withAlpha(th.panel, 226));
            for (int i = 0; i < rowCount(); ++i) {
                const Row& r = rows_[static_cast<size_t>(i)];
                const bool foc = i == focus_, hov = i == hover_ && r.enabled;
                if (r.id == RowId::JoinHeader) {
                    const float x = r.rect.x;
                    p.label(d, {x + 22, r.rect.y, 300, r.rect.h}, tr("SERVER NAME"), th.brass, TextAlign::Left, 16);
                    p.label(d, {x + 330, r.rect.y, 230, r.rect.h}, tr("MAP"), th.brass, TextAlign::Left, 16);
                    p.label(d, {x + 570, r.rect.y, 190, r.rect.h}, tr("MODE"), th.brass, TextAlign::Left, 16);
                    p.label(d, {x + 770, r.rect.y, 110, r.rect.h}, tr("PLAYERS"), th.brass, TextAlign::Center, 16);
                    p.label(d, {x + 890, r.rect.y, 80, r.rect.h}, tr("PING"), th.brass, TextAlign::Right, 16);
                    p.label(d, {x + 990, r.rect.y, 150, r.rect.h}, tr("MODS"), th.brass, TextAlign::Left, 16);
                    p.rule(d, r.rect.x, r.rect.bottom(), r.rect.w);
                } else if (r.id == RowId::JoinServer) {
                    const JoinEntry& s = entries_[static_cast<size_t>(r.index)];
                    const bool selected = r.index == selectedServer_;
                    d.panel(p.map(r.rect), PanelStyle::Card, hov || selected ? th.panelRaised : th.panel);
                    if (foc)
                        p.focus(d, p.map(r.rect));
                    else if (selected)
                        d.outline(p.map(r.rect), th.gilt, 2.0f, 4);
                    const Color c = foc ? th.good : (s.custom ? th.text : rgba(122, 172, 232));
                    const float x = r.rect.x;
                    p.text(d, {x + 22, r.rect.y, 300, r.rect.h}, s.name + (s.locked ? tr("  [lock]") : ""),
                           FontRole::Body, c, TextAlign::Left, 24);
                    p.text(d, {x + 330, r.rect.y, 230, r.rect.h}, s.known ? levelName(s.level) : "-", FontRole::Small,
                           th.textMuted, TextAlign::Left, 20);
                    p.text(d, {x + 570, r.rect.y, 190, r.rect.h}, s.known ? tr(s.modeLabel) : "-", FontRole::Small,
                           th.text, TextAlign::Left, 20);
                    p.text(d, {x + 770, r.rect.y, 110, r.rect.h},
                           s.known ? std::to_string(s.players) + "/" + std::to_string(s.maxPlayers) : "-",
                           FontRole::Body, th.text, TextAlign::Center, 22);
                    p.text(d, {x + 890, r.rect.y, 80, r.rect.h}, s.known ? std::to_string(s.pingMs) : "-",
                           FontRole::Small, th.textMuted, TextAlign::Right, 20);
                    p.text(d, {x + 990, r.rect.y, 150, r.rect.h}, s.mods.empty() ? "-" : s.mods, FontRole::Small,
                           th.textMuted, TextAlign::Left, 18);
                } else if (r.id == RowId::LobbyInfo) {
                    p.text(d, {r.rect.x + 22, r.rect.y, r.rect.w - 44, r.rect.h}, r.label, FontRole::Body, th.textMuted,
                           TextAlign::Left, 26);
                } else if (r.kind == RowKind::Action) {
                    button(i, r.id == RowId::JoinConnect ? 32.0f : 26.0f);
                } else {
                    field(i, 22);
                }
            }
            p.text(d, {kM, 944, 800, 32}, tr("Available Servers: ") + std::to_string(entries_.size()), FontRole::Small,
                   th.textMuted, TextAlign::Left, 20);
            const Rect pv = joinPreview();
            if (!entries_.empty()) {
                const JoinEntry& e = entries_[static_cast<size_t>(
                    std::clamp(selectedServer_, 0, static_cast<int>(entries_.size()) - 1))];
                const LevelEntry me = findMap(e.known ? e.level : std::string());
                drawMapCard(d, p, {pv.x, pv.y, pv.w, 315}, me, st.now);
                p.text(d, {pv.x, pv.y + 326, pv.w, 46}, e.name, heading, th.heading, TextAlign::Left, 34);
                const float y = pv.y + 380;
                statLine(pv.x, y, pv.w, tr("ADDRESS"), e.address, th.text);
                statLine(pv.x, y + 36, pv.w, tr("MAP"),
                         e.known ? (me.title.empty() ? levelName(e.level) : me.title) : "-", th.text);
                statLine(pv.x, y + 72, pv.w, tr("MODE"), e.known ? tr(e.modeLabel) : "-", th.text);
                statLine(pv.x, y + 108, pv.w, tr("PLAYERS"),
                         e.known ? std::to_string(e.players) + " / " + std::to_string(e.maxPlayers) : "-", th.text);
                statLine(pv.x, y + 144, pv.w, tr("PING"), e.known ? std::to_string(e.pingMs) + tr(" ms") : "-",
                         th.text);
                statLine(pv.x, y + 180, pv.w, tr("PASSWORD"), e.locked ? tr("required") : tr("none"),
                         e.locked ? th.ember : th.text);
                statLine(pv.x, y + 216, pv.w, tr("MODS"), e.mods.empty() ? tr("none") : e.mods, th.text);
                if (showInfo_ && !me.description.empty())
                    lineWrapped({pv.x, y + 258, pv.w, 26}, me.description, FontRole::Small, 19, th.textMuted, 3, 26);
            } else {
                d.panel(p.map(pv), PanelStyle::Inset, withAlpha(th.inset, 200));
                p.text(d, pv, st.lanScanning ? tr("Searching ...") : tr("No server selected"), FontRole::Heading,
                       th.textMuted, TextAlign::Center, 30);
            }
            break;
        }
        case MpPage::Lobby: {
            const bool team = st.mode == GameMode::TeamDeathmatch;
            if (original)
                d.panel(p.map({68, 214, 1044, 456}), pane, rgba(23, 17, 12));
            int infoOrd = 0;
            for (int i = 0; i < rowCount(); ++i) {
                const Row& r = rows_[static_cast<size_t>(i)];
                switch (r.id) {
                    case RowId::LobbyInfo:
                        p.text(d, r.rect, r.label, FontRole::Body,
                               infoOrd == 2 ? th.ember : (infoOrd == 0 ? th.text : th.textMuted), TextAlign::Left,
                               infoOrd == 0 ? 26.0f : 22.0f);
                        ++infoOrd;
                        break;
                    case RowId::LobbyPlayer: {
                        const RosterRow& pl = st.roster[static_cast<size_t>(r.index)];
                        d.panel(p.map(r.rect), pl.self ? PanelStyle::Card : PanelStyle::Inset,
                                pl.self ? th.panelRaised : withAlpha(th.inset, 200));
                        if (pl.self)
                            d.outline(p.map(r.rect), th.gilt, 2.0f, 4);
                        const Color sw = pl.colour >= 0 ? colourRgba(pl.colour)
                                         : pl.team >= 0 ? teamRgba(st.teamColors, pl.team)
                                                        : colourRgba(pl.id);
                        if (r.rect.w < 450 || r.rect.h < 38) {
                            // Three or four teams, or a full server. Reserve room for Ready even with long names.
                            const bool stacked = r.rect.h >= 44;
                            const float nameH = stacked ? r.rect.h * 0.55f : r.rect.h;
                            d.rect(p.map({r.rect.x + 6, r.rect.y + 4, 5, r.rect.h - 8}), sw, 2);
                            p.text(d, {r.rect.x + 18, r.rect.y, r.rect.w - (stacked ? 24 : 112), nameH},
                                   pl.name + (pl.self ? tr("  (you)") : "") + (pl.host ? tr("  host") : ""),
                                   FontRole::Body, pl.self ? th.heading : th.text, TextAlign::Left,
                                   stacked ? 21.0f : 17.0f);
                            if (stacked)
                                p.text(d, {r.rect.x + 18, r.rect.y + nameH, r.rect.w - 112, r.rect.h - nameH},
                                       pl.characterName, FontRole::Small, th.textMuted, TextAlign::Left, 16);
                            const float offset = stacked ? nameH : 0.0f;
                            p.text(d, {r.rect.right() - 90, r.rect.y + offset, 82, r.rect.h - offset},
                                   pl.ready ? tr("READY") : tr("WAITING"), FontRole::Small,
                                   pl.ready ? th.good : th.textMuted, TextAlign::Right, 15);
                            break;
                        }
                        d.rect(p.map({r.rect.x + 12, r.rect.y + 9, 14, r.rect.h - 18}), sw, 3);
                        const bool showPing = pl.pingMs >= 0 && r.rect.w > 600;
                        p.text(d, {r.rect.x + 40, r.rect.y, r.rect.w - (showPing ? 390.0f : 220.0f), r.rect.h},
                               pl.name + (pl.self ? tr("  (you)") : "") + (pl.host ? tr("  host") : "") +
                                   (pl.characterName.empty() ? std::string() : tr("   as ") + pl.characterName),
                               FontRole::Body, pl.self ? th.heading : th.text, TextAlign::Left, 24);
                        if (showPing)
                            p.text(d, {r.rect.right() - 340, r.rect.y, 100, r.rect.h},
                                   std::to_string(pl.pingMs) + " ms", FontRole::Small, th.textMuted, TextAlign::Right,
                                   18);
                        const Rect pill{r.rect.right() - 128, r.rect.y + 8, 116, r.rect.h - 16};
                        d.rect(p.map(pill), pl.ready ? withAlpha(th.good, 70) : withAlpha(rgba(0, 0, 0), 110),
                               6 * lf_.scale);
                        d.outline(p.map(pill), pl.ready ? th.good : th.brassDim, 1.5f, 6 * lf_.scale);
                        p.text(d, pill, pl.ready ? tr("READY") : tr("WAITING"), FontRole::Small,
                               pl.ready ? th.good : th.textMuted, TextAlign::Center, 16);
                        break;
                    }
                    case RowId::LobbyCharacter:
                        break; // drawn inside the character panel below
                    case RowId::LobbyKick:
                        field(i, 26);
                        break;
                    case RowId::LobbyChat: {
                        d.panel(p.map(r.rect), PanelStyle::Inset, withAlpha(th.inset, r.enabled ? 230 : 120));
                        if (i == focus_)
                            p.focus(d, p.map(r.rect));
                        std::string v = chatInput_;
                        const bool ed = i == focus_ && editing_;
                        if (ed)
                            v += (static_cast<long long>(st.now * 2) & 1) ? "_" : " ";
                        if (v.empty())
                            p.text(d, {r.rect.x + 16, r.rect.y, r.rect.w - 32, r.rect.h}, tr("Press Select to chat"),
                                   FontRole::Small, original ? th.textMuted : th.textDisabled, TextAlign::Left, 20);
                        else
                            p.text(d, {r.rect.x + 16, r.rect.y, r.rect.w - 32, r.rect.h}, tr("Say: ") + v,
                                   FontRole::Body, ed ? th.ember : th.text, TextAlign::Left, 22);
                        break;
                    }
                    case RowId::LobbyReady: {
                        const bool foc = i == focus_, hov = i == hover_ && r.enabled;
                        if (original) {
                            p.plateButton(d, r.rect, st.selfReady ? tr("Ready (cancel)") : tr("Ready up"), foc,
                                          r.enabled, 28);
                            break;
                        }
                        d.panel(p.map(r.rect), PanelStyle::Card,
                                !r.enabled     ? withAlpha(th.panel, 120)
                                : st.selfReady ? withAlpha(th.good, 60)
                                : hov          ? th.panelRaised
                                               : th.panel);
                        if (foc)
                            p.focus(d, p.map(r.rect));
                        p.text(d, r.rect, st.selfReady ? tr("Ready (cancel)") : tr("Ready up"), FontRole::Heading,
                               !r.enabled ? th.textDisabled : (st.selfReady ? th.good : (foc ? th.heading : th.text)),
                               TextAlign::Center, 28);
                        break;
                    }
                    default:
                        button(i, r.id == RowId::LobbyStart ? 30.0f : 26.0f);
                        break;
                }
            }
            { // character select in every mode: preview, name, description, selector
                const CharacterEntry ch = selectedCharacter(st);
                const Rect cpn{80, 676, 1020, 314};
                d.panel(p.map(cpn), pane, withAlpha(th.panel, 226));
                const Rect stage{cpn.x + 20, cpn.y + 20, 280, cpn.h - 40};
                const Color cc = colourRgba(setup_.colour);
                d.gradient(p.map(stage), mix(cc, rgba(0, 0, 0), 0.75f), rgba(10, 6, 4));
                d.outline(p.map(stage), th.brassDim, 2.0f);
                drawCharacter(d, p, stage.inset(6), ch, st.now);
                p.label(d, {430, cpn.y + 20, 600, 28},
                        st.hosting ? tr("YOUR CHARACTER (HOST)") : tr("CHOOSE YOUR CHARACTER"), th.brass,
                        TextAlign::Left, 16);
                p.text(d, {430, cpn.y + 48, 640, 64}, ch.name.empty() ? std::string("-") : tr(ch.name), heading,
                       th.heading, TextAlign::Left, 52);
                if (original) {
                    lineWrapped({430, cpn.y + 116, 640, 28}, tr(ch.description), FontRole::Body, 24, th.text, 2, 28);
                    p.text(d, {430, cpn.y + 184, 640, 30}, tr("Your character, shown locally and to other players."),
                           FontRole::Small, th.textMuted, TextAlign::Left, 20);
                } else {
                    p.text(d, {430, cpn.y + 112, 640, 34}, ch.model, FontRole::Body, th.textMuted, TextAlign::Left, 24);
                    lineWrapped({430, cpn.y + 150, 640, 28}, tr(ch.description), FontRole::Small, 21, th.text, 2, 28);
                }
                if (const int ci = rowOf(RowId::LobbyCharacter); ci >= 0)
                    field(ci, 26);
            }
            int ready = 0;
            for (const RosterRow& pl : st.roster)
                ready += pl.ready ? 1 : 0;
            if (team) {
                const int teams = lobbyColumns(st);
                const float colW = kRosterWidth / static_cast<float>(teams);
                for (int t = 0; t < teams; ++t) {
                    const float x = kM + static_cast<float>(t) * colW;
                    d.rect(p.map({x, 258, colW - 20, 6}), teamRgba(st.teamColors, t));
                    int cnt = 0;
                    for (const RosterRow& pl : st.roster)
                        cnt += pl.team == t ? 1 : 0;
                    p.text(d, {x, 218, colW * 0.55f, 40}, tr(teamName(st.teamNames, t)), FontRole::Heading, th.heading,
                           TextAlign::Left, 30);
                    p.text(d, {x + colW * 0.5f, 218, colW * 0.5f - 20, 40}, std::to_string(cnt) + tr(" players"),
                           FontRole::Small, th.textMuted, TextAlign::Right, 20);
                }
            } else {
                p.label(d, {kM, 232, 400, 28},
                        tr("PLAYERS  ") + std::to_string(st.roster.size()) + " / " + std::to_string(st.maxPlayers),
                        th.brass, TextAlign::Left, 16);
                p.label(d, {kM + 500, 232, 520, 28}, std::to_string(ready) + tr(" READY"), th.brass, TextAlign::Right,
                        16);
            }
            const LevelEntry me = findMap(st.level);
            const Rect pv = lobbyPreview();
            drawMapCard(d, p, pv, me, st.now);
            d.rect(p.map({pv.x, pv.y, pv.w, 70}), rgba(0, 0, 0, 130));
            p.text(d, {pv.x + 14, pv.y + 10, pv.w - 28, 50}, me.title.empty() ? std::string("-") : me.title, heading,
                   th.heading, TextAlign::Left, 36);
            // The host has an extra kick selector above the chat input. Leave it visible and clickable.
            const int kick = rowOf(RowId::LobbyKick);
            const float controlsTop = rows_[static_cast<size_t>(kick >= 0 ? kick : rowOf(RowId::LobbyChat))].rect.y;
            const Rect cp{pv.x, pv.bottom() + 16, pv.w, controlsTop - (pv.bottom() + 16) - 10};
            d.panel(p.map(cp), PanelStyle::Inset, withAlpha(th.inset, 215));
            p.label(d, {cp.x + 16, cp.y + 6, 300, 26}, tr("CHAT"), th.brass, TextAlign::Left, 15);
            {
                const size_t maxLines = 5;
                const size_t from = st.chat.size() > maxLines ? st.chat.size() - maxLines : 0;
                float y = cp.y + 34;
                for (size_t k = from; k < st.chat.size(); ++k, y += 31) {
                    const HudChatLine& c = st.chat[k];
                    p.text(d, {cp.x + 16, y, cp.w - 32, 30}, c.who.empty() ? c.text : c.who + ": " + c.text,
                           FontRole::Small, c.who.empty() ? th.textMuted : th.text, TextAlign::Left, 20);
                }
                if (st.chat.empty())
                    p.text(d, {cp.x + 16, y, cp.w - 32, 30}, tr("No messages yet."), FontRole::Small, th.textDisabled,
                           TextAlign::Left, 20);
            }
            if (st.countdownSec >= 0) {
                d.rect(view, withAlpha(rgba(0, 0, 0), 150));
                d.panel(p.map({660, 380, 600, 260}), original ? PanelStyle::OriginalWindow : PanelStyle::Main,
                        withAlpha(th.panelRaised, 240));
                p.text(d, {680, 396, 560, 56}, tr("Match starts in"), FontRole::Heading, th.textMuted,
                       TextAlign::Center, 34);
                p.text(d, {680, 450, 560, 160},
                       std::to_string(std::max(0, static_cast<int>(std::ceil(st.countdownSec)))), FontRole::Title,
                       th.heading, TextAlign::Center, 130);
            }
            break;
        }
    }

    const bool loadingCard = page_ == MpPage::Lobby && st.phase != MatchPhaseView::Lobby && st.conn == Conn::Connected;
    if (loadingCard)
        p.confirmCard(d, design::pause::cardPanel(2), tr("Loading..."),
                      st.level.empty() ? tr("The match is starting.") : tr("Loading ") + levelName(st.level) + ".");

    std::vector<Hint> hs = hints;
    const std::vector<Rect> rs =
        p.layoutHints(hs, profile ? 1640.0f : kDesignW - design::mp::kMargin, false,
                      profile    ? 894
                      : original ? 995
                                 : design::mp::kFooterY,
                      design::mp::kHintH, design::mp::kHintGlyph, design::mp::kHintGap, FontRole::Body);
    for (size_t i = 0; i < hs.size(); ++i)
        p.drawHint(d, hs[i], p.map(rs[i]), false, design::mp::kHintGlyph, FontRole::Body);
}

// ---- in-game HUD ----

namespace {
// Design rects (the 1920 x 1080 canvas) of the results screen's buttons: a row at the bottom right of the panel (the
// panel is {110, 60, 1700, 960}).
std::vector<Rect> resultsButtonDesign(size_t count, bool original) {
    std::vector<Rect> out;
    const float w = original ? 286.0f : count > 3 ? 236.0f : 262.0f, h = 66.0f, gap = 14.0f;
    const float extra = original && count ? 78.0f : 0.0f; // "Back to lobby" and two brass end caps
    const float right = 110.0f + 1700.0f - 44.0f, y = 60.0f + 960.0f - 100.0f;
    float x = right - static_cast<float>(count) * w - static_cast<float>(count > 0 ? count - 1 : 0) * gap - extra;
    for (size_t i = 0; i < count; ++i) {
        out.push_back({x, y, w + (i == 0 ? extra : 0), h});
        x = out.back().right() + gap;
    }
    return out;
}
} // namespace

namespace {
// Design rects of the vote cards: a row of up to three above the results buttons.
constexpr float kVoteY = 640, kVoteCardH = 170;
std::vector<Rect> mapVoteDesign(size_t count) {
    std::vector<Rect> out;
    const float gap = 16, left = 110 + 44, w = (1700 - 88 - 2 * gap) / 3.0f;
    for (size_t i = 0; i < count && i < 3; ++i)
        out.push_back({left + static_cast<float>(i) * (w + gap), kVoteY + 38, w, kVoteCardH});
    return out;
}
} // namespace

std::vector<Rect> mapVoteRects(size_t count, const Viewport& vp, const ScreenConfig& cfg) {
    const LayoutFrame lf = computeFrame(vp);
    const detail::Paint p(lf, cfg);
    std::vector<Rect> out;
    for (const Rect& r : mapVoteDesign(count))
        out.push_back(p.map(r));
    return out;
}

int mapVoteFrame(size_t count, int mine, const UiInput& in, const Viewport& vp, const ScreenConfig& cfg) {
    if (count == 0)
        return -1;
    const int n = static_cast<int>(std::min<size_t>(count, 3));
    if (in.pointerValid && in.leftClick) {
        const std::vector<Rect> rects = mapVoteRects(count, vp, cfg);
        for (int i = 0; i < n; ++i)
            if (rects[static_cast<size_t>(i)].contains(in.pointerX, in.pointerY))
                return i;
    }
    if (in.has(UiKey::PageNext))
        return mine < 0 ? 0 : (mine + 1) % n;
    if (in.has(UiKey::PagePrev))
        return mine < 0 ? n - 1 : (mine + n - 1) % n;
    return -1;
}

std::vector<Rect> resultsButtonRects(size_t count, const Viewport& vp, const ScreenConfig& cfg) {
    const LayoutFrame lf = computeFrame(vp);
    const detail::Paint p(lf, cfg);
    std::vector<Rect> out;
    for (const Rect& r : resultsButtonDesign(count, cfg.original))
        out.push_back(p.map(r));
    return out;
}

int ResultsMenu::frame(const std::vector<ResultsButton>& buttons, const UiInput& in, const Viewport& vp,
                       const ScreenConfig& cfg) {
    const int n = static_cast<int>(buttons.size());
    if (n == 0) {
        focus_ = -1;
        return -1;
    }
    if (focus_ < 0 || focus_ >= n || !buttons[static_cast<size_t>(focus_)].enabled) {
        focus_ = -1;
        for (int i = 0; i < n && focus_ < 0; ++i)
            if (buttons[static_cast<size_t>(i)].enabled)
                focus_ = i;
    }
    const auto move = [&](int dir) {
        for (int i = focus_ + dir; i >= 0 && i < n; i += dir)
            if (buttons[static_cast<size_t>(i)].enabled) {
                focus_ = i;
                return;
            }
    };
    for (UiKey k : in.keys) {
        if (k == UiKey::Left || k == UiKey::Up)
            move(-1);
        else if (k == UiKey::Right || k == UiKey::Down)
            move(1);
    }
    int pressed = -1;
    if (in.pointerValid) {
        const std::vector<Rect> rects = resultsButtonRects(buttons.size(), vp, cfg);
        for (int i = 0; i < n; ++i)
            if (buttons[static_cast<size_t>(i)].enabled &&
                rects[static_cast<size_t>(i)].contains(in.pointerX, in.pointerY)) {
                if (in.pointerMoved || in.leftClick)
                    focus_ = i;
                if (in.leftClick)
                    pressed = i;
            }
    }
    if (pressed < 0 && in.has(UiKey::Confirm) && focus_ >= 0)
        pressed = focus_;
    return pressed;
}

std::vector<RosterRow> sortedRoster(std::vector<RosterRow> r) {
    std::stable_sort(r.begin(), r.end(), [](const RosterRow& a, const RosterRow& b) {
        if (a.eliminated != b.eliminated)
            return !a.eliminated; // a mode with lives: the players still in first
        if (a.score != b.score)
            return a.score > b.score; // points first (a standard match: score = kills)
        if (a.kills != b.kills)
            return a.kills > b.kills;
        if (a.deaths != b.deaths)
            return a.deaths < b.deaths;
        return a.id < b.id;
    });
    return r;
}

namespace {

std::string mmss(int sec) {
    char b[16];
    std::snprintf(b, sizeof b, "%d:%02d", std::max(0, sec) / 60, std::max(0, sec) % 60);
    return b;
}

// Keep the fixed map and action hit areas clear even in a twelve-player match. A vote leaves room for
// six rows per column. Unbalanced teams can use the same score strip as a three or four team game.
constexpr float kStandingsTop = 168, kStandingsHeader = 36, kWinnerHeight = 90, kBoardFooter = 64;
struct StandingsLayout {
    Rect box{110, 60, 1700, 960};
    bool byTeam = false;
    bool split = false;
    int perColumn = 0;
    float teamHeader = 0;
    float rowStep = 0;
};

StandingsLayout standingsLayout(const HudState& hs, bool original) {
    StandingsLayout layout;
    const bool vote = hs.results && !hs.vote.empty();
    const int count = static_cast<int>(hs.roster.size());
    layout.perColumn = count;
    if (hs.mode == GameMode::TeamDeathmatch) {
        if (hs.teamCount <= 2) {
            const int first = static_cast<int>(std::count_if(hs.roster.begin(), hs.roster.end(),
                                                             [](const RosterRow& r) { return (r.team & 1) == 0; }));
            const int larger = std::max(first, count - first);
            layout.byTeam = !vote || larger <= 6;
            if (layout.byTeam)
                layout.perColumn = larger;
        }
        layout.teamHeader = layout.byTeam ? 76.0f : 92.0f;
    }
    if (vote && !layout.byTeam && count > 6) {
        layout.split = true;
        layout.perColumn = (count + 1) / 2;
    }
    const float lines = static_cast<float>(std::max(1, layout.perColumn));
    const float header = kStandingsTop + layout.teamHeader + kStandingsHeader;
    const float step = hs.results ? 52.0f : 56.0f;
    if (original && !hs.results) {
        // A small party should still see the game around the score table while holding F4.
        layout.box.h = std::min(layout.box.h, header + lines * step + kBoardFooter);
        layout.box.y = (kDesignH - layout.box.h) * 0.5f;
    }
    const float footer = hs.results ? (hs.resultsButtons.empty() ? 82.0f : 124.0f) : kBoardFooter;
    const float bottom = vote ? kVoteY - 16 : layout.box.bottom() - footer;
    const float firstRow = layout.box.y + header + (hs.results ? kWinnerHeight : 0);
    layout.rowStep = std::min(step, (bottom - firstRow) / lines);
    return layout;
}

// One standings table (header + rows) in a design rect: rank, colour swatch, name, kills, deaths, ping, time.
void drawStandings(DrawList& d, const detail::Paint& p, const Rect& box, const std::vector<RosterRow>& rows,
                   const HudState& hs, const StandingsLayout& layout, int first = 0) {
    const bool coop = hs.mode == GameMode::Coop;
    const bool lives = !coop && hs.livesMode; // the PING column shows the lives left (OUT when eliminated)
    const bool scoreMode = !coop && hs.scoreMode;
    const char* killsLabel = coop ? "CREATURES" : scoreMode ? "SCORE" : "KILLS";
    const float colStep = box.w < 900 ? 100.0f : 150.0f;
    const Theme& th = p.th();
    const float W = box.w;
    const float tEnd = W - 20, pEnd = tEnd - colStep, dEnd = pEnd - colStep, kEnd = dEnd - colStep;
    const float hy = box.y;
    p.label(d, {box.x + 70, hy, 300, 28}, tr("PLAYER"), th.brass, TextAlign::Left, 17);
    p.label(d, {box.x + kEnd - 110, hy, 110, 28}, tr(killsLabel), th.brass, TextAlign::Right, 17);
    p.label(d, {box.x + dEnd - 110, hy, 110, 28}, tr("DEATHS"), th.brass, TextAlign::Right, 17);
    p.label(d, {box.x + pEnd - 110, hy, 110, 28}, lives ? tr("LIVES") : tr("PING"), th.brass, TextAlign::Right, 17);
    p.label(d, {box.x + tEnd - 110, hy, 110, 28}, tr("TIME"), th.brass, TextAlign::Right, 17);
    float y = hy + kStandingsHeader;
    const int end = std::min(static_cast<int>(rows.size()), first + layout.perColumn);
    for (int i = first; i < end; ++i) {
        const RosterRow& r = rows[static_cast<size_t>(i)];
        const int rank = i + 1;
        const Rect rr{box.x, y, W, layout.rowStep - (layout.rowStep < 36 ? 3 : 6)};
        const float size = std::min(rr.h, 28.0f);
        d.panel(p.map(rr), r.self ? PanelStyle::Card : PanelStyle::Inset,
                r.self ? th.panelRaised : withAlpha(th.inset, 190));
        if (r.self)
            d.outline(p.map(rr), th.gilt, 2.5f, 4);
        if (!coop)
            p.text(d, {rr.x + 8, rr.y, 44, rr.h}, std::to_string(rank), FontRole::Numeric,
                   rank == 1 ? th.gilt : th.textMuted, TextAlign::Center, 26);
        const Color sw = hs.mode == GameMode::TeamDeathmatch && r.team >= 0
                             ? teamRgba(hs.teamColors, r.team)
                             : colourRgba(r.colour >= 0 ? r.colour : r.id);
        d.rect(p.map({rr.x + 60, rr.y + 8, 10, rr.h - 16}), sw, 3);
        p.text(d, {rr.x + 84, rr.y, kEnd - 84 - 130, rr.h},
               r.name + (r.self ? tr("  (you)") : "") +
                   (r.characterName.empty() ? std::string() : tr("   as ") + r.characterName),
               FontRole::Body, r.self ? th.heading : th.text, TextAlign::Left, size);
        p.text(d, {rr.x + kEnd - 110, rr.y, 110, rr.h}, std::to_string(scoreMode ? r.score : r.kills),
               FontRole::Numeric, th.heading, TextAlign::Right, std::min(rr.h, 30.0f));
        p.text(d, {rr.x + dEnd - 110, rr.y, 110, rr.h}, std::to_string(r.deaths), FontRole::Numeric, th.textMuted,
               TextAlign::Right, size);
        if (lives)
            p.text(d, {rr.x + pEnd - 110, rr.y, 110, rr.h},
                   r.eliminated  ? tr("OUT")
                   : r.lives < 0 ? std::string("-")
                                 : std::to_string(r.lives),
                   r.eliminated ? FontRole::Body : FontRole::Numeric, r.eliminated ? th.bad : th.heading,
                   TextAlign::Right, size);
        else
            p.text(d, {rr.x + pEnd - 110, rr.y, 110, rr.h}, r.pingMs < 0 ? std::string("-") : std::to_string(r.pingMs),
                   FontRole::Numeric, th.textMuted, TextAlign::Right, size);
        p.text(d, {rr.x + tEnd - 110, rr.y, 110, rr.h}, mmss(r.timeSec), FontRole::Numeric, th.textMuted,
               TextAlign::Right, size);
        y += layout.rowStep;
    }
}

} // namespace

DrawList drawHud(const HudState& hs, const Viewport& vp, const ScreenConfig& cfg, float chatLifeSec, int maxLines,
                 float killLifeSec) {
    DrawList d;
    const LayoutFrame lf = computeFrame(vp);
    const detail::Paint p(lf, cfg);
    const Theme& th = cfg.theme;
    const Rect view{lf.view.x, lf.view.y, lf.view.w, lf.view.h};
    const PanelStyle window = cfg.original ? PanelStyle::OriginalWindow : PanelStyle::Main;
    const FontRole heading = cfg.original ? FontRole::Game : FontRole::Title;
    if (hs.scoreboard || hs.results) {
        const std::vector<RosterRow> rows = sortedRoster(hs.roster);
        const bool teamGame = hs.mode == GameMode::TeamDeathmatch;
        const int ts[4] = {hs.scoreMode ? hs.teamScore[0] : hs.teamKills[0],
                           hs.scoreMode ? hs.teamScore[1] : hs.teamKills[1], hs.teamScore[2], hs.teamScore[3]};
        const StandingsLayout layout = standingsLayout(hs, cfg.original);
        const Rect box = layout.box;
        d.rect(view, withAlpha(th.backdropEdge, hs.results ? 190 : cfg.original ? 104 : 150));
        d.panel(p.map(box), window, withAlpha(th.panel, 238));
        const bool coop = hs.mode == GameMode::Coop;
        const std::string head =
            hs.results ? (coop ? (hs.levelComplete ? tr("Level Complete") : tr("Party Defeated")) : tr("Match Over"))
                       : (hs.serverName.empty() ? tr("Scoreboard") : hs.serverName);
        if (cfg.original)
            p.plateButton(d, {box.x + 44, box.y + 24, 780, 72}, head);
        else
            p.text(d, {box.x + 44, box.y + 20, 900, 76}, head, FontRole::Title, th.heading, TextAlign::Left, 60);
        std::string sub = (hs.modeName.empty() ? tr(modeName(hs.mode)) : hs.modeName) +
                          (hs.goal.empty() ? std::string() : " - " + hs.goal) + "   " + levelName(hs.level);
        if (hs.results && !hs.serverName.empty())
            sub = hs.serverName + "   " + sub;
        p.text(d, {box.x + 46, box.y + 96, 1000, 36}, sub, FontRole::Body, th.textMuted, TextAlign::Left, 26);
        // Limit chips, top right.
        float cx = box.right() - 44;
        const auto chip = [&](const std::string& k, const std::string& v) {
            const float w = 230;
            cx -= w;
            d.panel(p.map({cx, box.y + 26, w, 100}), PanelStyle::Inset, withAlpha(th.inset, 220));
            p.label(d, {cx + 16, box.y + 34, w - 32, 26}, k, th.brass, TextAlign::Left, 15);
            p.text(d, {cx + 16, box.y + 62, w - 32, 56}, v, FontRole::Numeric, th.heading, TextAlign::Left, 44);
            cx -= 16;
        };
        if (coop) {
            int kills = 0, deaths = 0;
            for (const RosterRow& r : rows) {
                kills += r.kills;
                deaths += r.deaths;
            }
            chip(tr("PARTY DEATHS"), std::to_string(deaths));
            chip(tr("CREATURES SLAIN"), std::to_string(kills));
        }
        if (hs.timeLeftSec >= 0)
            chip(hs.results ? tr("TIME") : tr("TIME LEFT"), mmss(hs.timeLeftSec));
        if (hs.fragLimit > 0 && !coop)
            chip(hs.scoreMode ? tr("SCORE LIMIT") : tr("FRAG LIMIT"), std::to_string(hs.fragLimit));
        p.ornateRule(d, p.map({box.x + 44, 0, 0, 0}).x, p.map({box.right() - 44, 0, 0, 0}).x,
                     p.map({0, box.y + 150, 0, 0}).y, false);
        float top = box.y + kStandingsTop;
        const bool voteOn = hs.results && !hs.vote.empty();
        // Winner banner on the results screen.
        std::string winner;
        if (hs.results && coop) {
            winner = hs.levelComplete ? tr("Level complete") : tr("The party was defeated");
        } else if (hs.results && !rows.empty()) {
            if (teamGame) {
                int best = 0;
                bool tie = false;
                for (int t = 1; t < std::clamp(hs.teamCount, 2, 4); ++t) {
                    if (ts[t] > ts[best]) {
                        best = t;
                        tie = false;
                    } else if (ts[t] == ts[best]) {
                        tie = true;
                    }
                }
                winner = tie ? tr("Draw") : tr("Team ") + tr(teamName(hs.teamNames, best)) + tr(" wins");
            } else if (rows.size() > 1 && rows[0].score == rows[1].score && rows[0].kills == rows[1].kills &&
                       rows[0].deaths == rows[1].deaths) {
                winner = tr("Draw");
            } else {
                winner = rows[0].name + (rows[0].self ? tr(" (you) win") : tr(" wins"));
                if (rows[0].self)
                    winner = tr("You win");
            }
            if (!hs.winnerText.empty()) // the match's own decision (last one standing) wins over the standings
                winner = hs.winnerText;
        }
        if (!winner.empty()) {
            d.panel(p.map({box.x + 44, top, box.w - 88, 72}), PanelStyle::Card, th.panelRaised);
            p.text(d, {box.x + 60, top, box.w - 120, 72}, winner, FontRole::Heading,
                   coop ? (hs.levelComplete ? th.good : th.bad) : th.hudAccent, TextAlign::Center, 46);
            top += kWinnerHeight;
        }
        if (teamGame && !layout.byTeam) {
            // Use score cards when there aren't two matching columns below.
            const int n = std::clamp(hs.teamCount, 2, 4);
            const float cw = (box.w - 88 - static_cast<float>(n - 1) * 16) / static_cast<float>(n);
            for (int t = 0; t < n; ++t) {
                const float x = box.x + 44 + static_cast<float>(t) * (cw + 16);
                d.panel(p.map({x, top, cw, 76}), PanelStyle::Inset, withAlpha(th.inset, 220));
                d.rect(p.map({x, top, cw, 6}), teamRgba(hs.teamColors, t));
                p.text(d, {x + 14, top + 8, cw - 140, 64}, tr("Team ") + tr(teamName(hs.teamNames, t)),
                       FontRole::Heading, th.heading, TextAlign::Left, 32);
                p.text(d, {x + cw - 130, top + 6, 116, 68}, std::to_string(ts[t]), FontRole::Numeric,
                       teamRgba(hs.teamColors, t), TextAlign::Right, 52);
            }
        }
        if (layout.byTeam) {
            for (int t = 0; t < 2; ++t) {
                const float x = box.x + 44 + static_cast<float>(t) * 818;
                d.rect(p.map({x, top, 790, 6}), teamRgba(hs.teamColors, t));
                p.text(d, {x, top + 10, 400, 56}, tr("Team ") + tr(teamName(hs.teamNames, t)), FontRole::Heading,
                       th.heading, TextAlign::Left, 38);
                p.text(d, {x + 440, top + 6, 350, 64}, std::to_string(ts[t]), FontRole::Numeric,
                       teamRgba(hs.teamColors, t), TextAlign::Right, 56);
                std::vector<RosterRow> mine;
                for (const RosterRow& r : rows)
                    if ((r.team & 1) == t)
                        mine.push_back(r);
                drawStandings(d, p, {x, top + layout.teamHeader, 790, 0}, mine, hs, layout);
            }
        } else if (layout.split) {
            for (int i = 0; i < 2; ++i)
                drawStandings(d, p, {box.x + 44 + static_cast<float>(i) * 818, top + layout.teamHeader, 790, 0}, rows,
                              hs, layout, i * layout.perColumn);
        } else {
            drawStandings(d, p, {box.x + 44, top + layout.teamHeader, box.w - 88, 0}, rows, hs, layout);
        }
        if (voteOn) { // the map vote: one picture card per candidate
            p.label(d, {box.x + 46, kVoteY, 900, 30}, tr("VOTE FOR THE NEXT MAP"), th.brass, TextAlign::Left, 17);
            p.text(d, {box.x + 600, kVoteY - 6, box.w - 600 - 44, 38}, tr("Click a map or press Q / E"),
                   FontRole::Small, th.textMuted, TextAlign::Right, 20);
            const std::vector<Rect> cards = mapVoteDesign(hs.vote.size());
            for (size_t i = 0; i < cards.size(); ++i) {
                const VoteCandidate& v = hs.vote[i];
                const Rect& c = cards[i];
                const bool mine = static_cast<int>(i) == hs.voteMine, won = static_cast<int>(i) == hs.voteWinner;
                d.panel(p.map(c), mine || won ? PanelStyle::Card : PanelStyle::Inset,
                        mine || won ? th.panelRaised : withAlpha(th.inset, 225));
                if (mine || won)
                    d.outline(p.map(c), won ? th.good : th.hudAccent, 3.0f, 4);
                const Rect pic{c.x + 10, c.y + 10, 300, 111};
                if (v.previewId)
                    d.image(p.map(pic), ImageRef{ImageKind::LevelPreview, v.previewId});
                else
                    drawMapArt(d, p, pic, v.name, 0, hs.now);
                d.outline(p.map(pic), withAlpha(th.brass, 150), 1.5f, 3);
                p.text(d, {c.x + 328, c.y + 8, c.w - 340, 80}, std::to_string(v.votes), FontRole::Numeric,
                       v.votes > 0 ? th.heading : th.textMuted, TextAlign::Center, 64);
                p.label(d, {c.x + 328, c.y + 82, c.w - 340, 28}, v.votes == 1 ? tr("VOTE") : tr("VOTES"), th.brass,
                        TextAlign::Center, 15);
                if (mine)
                    p.label(d, {c.x + 328, c.y + 106, c.w - 340, 28}, tr("YOUR PICK"), th.hudAccent, TextAlign::Center,
                            15);
                p.text(d, {c.x + 12, c.y + 124, c.w - 24, 40}, v.name, FontRole::Body,
                       mine || won ? th.heading : th.text, TextAlign::Left, 25);
            }
        }
        if (hs.results) {
            std::string next = hs.resultsText;
            if (hs.nextMatchSec >= 0)
                next = tr("Next match in ") + std::to_string(static_cast<int>(std::ceil(hs.nextMatchSec))) + " ...";
            if (next.empty())
                next = coop ? tr("Continuing to the next level ...") : tr("Returning to the lobby ...");
            if (hs.resultsButtons.empty()) {
                p.rule(d, box.x + 44, box.bottom() - 70, box.w - 88);
                p.text(d, {box.x + 44, box.bottom() - 62, box.w - 88, 48}, next, FontRole::Body, th.brass,
                       TextAlign::Center, 28);
            } else {
                // Buttons, right aligned at the bottom of the panel; the countdown (and a note) to their left.
                p.rule(d, box.x + 44, box.bottom() - 112, box.w - 88);
                const std::vector<Rect> rects = resultsButtonDesign(hs.resultsButtons.size(), cfg.original);
                float textRight = box.right() - 44;
                for (size_t i = 0; i < hs.resultsButtons.size() && i < rects.size(); ++i) {
                    const ResultsButton& b = hs.resultsButtons[i];
                    const bool focus = static_cast<int>(i) == hs.resultsFocus && b.enabled;
                    textRight = std::min(textRight, rects[i].x);
                    if (cfg.original) {
                        p.plateButton(d, rects[i], b.label, focus, b.enabled, 28);
                        continue;
                    }
                    d.panel(p.map(rects[i]), focus ? PanelStyle::Card : PanelStyle::Inset,
                            focus ? th.panelRaised : withAlpha(th.inset, b.enabled ? 230 : 130));
                    if (focus)
                        d.outline(p.map(rects[i]), th.hudAccent, 3.0f, 4);
                    p.text(d, {rects[i].x + 8, rects[i].y, rects[i].w - 16, rects[i].h}, b.label, FontRole::Heading,
                           !b.enabled ? th.textDisabled
                           : focus    ? th.heading
                                      : th.text,
                           TextAlign::Center, 28);
                }
                const float textW = textRight - 24 - (box.x + 44);
                if (textW > 100) {
                    p.text(d, {box.x + 44, box.bottom() - 100, textW, 40}, next, FontRole::Body, th.brass,
                           TextAlign::Left, 26);
                    if (!hs.resultsNote.empty())
                        p.text(d, {box.x + 44, box.bottom() - 62, textW, 34}, hs.resultsNote, FontRole::Small,
                               th.textMuted, TextAlign::Left, 21);
                }
            }
        } else {
            p.text(d, {box.x + 44, box.bottom() - 50, box.w - 88, 36}, tr("Hold F4 for the scoreboard"),
                   FontRole::Small, th.textMuted, TextAlign::Center, 20);
        }
    }
    if (!hs.banner.empty() && !hs.results) { // limit reached: banner before the next level
        d.panel(p.map({400, 20, 1120, 110}), window, withAlpha(th.panelRaised, 238));
        p.text(d, {420, 26, 1080, 60}, hs.banner, FontRole::Heading, th.heading, TextAlign::Center, 44);
        if (!hs.resultsText.empty())
            p.text(d, {420, 86, 1080, 36}, hs.resultsText, FontRole::Body, th.textMuted, TextAlign::Center, 24);
    }
    if (!hs.status.empty() && !hs.results && !hs.scoreboard) { // limits chip, top centre
        d.panel(p.map({640, 16, 640, 62}), PanelStyle::Inset, withAlpha(th.inset, 215));
        p.text(d, {652, 16, 616, 62}, hs.status, FontRole::Heading, th.text, TextAlign::Center, 30);
    }
    { // Kill feed: top right, newest at the bottom, fading.
        std::vector<const HudKill*> ks;
        for (const HudKill& k : hs.kills)
            if (hs.now - k.at < killLifeSec)
                ks.push_back(&k);
        if (ks.size() > 6)
            ks.erase(ks.begin(), ks.end() - 6);
        // Below the limits chip when it is up (the 800 wide rows reach under the chip's right half otherwise).
        float ky = hs.scoreboard || hs.results ? 1030.0f : hs.status.empty() ? 24.0f : 90.0f;
        if (!(hs.scoreboard || hs.results))
            for (const HudKill* k : ks) {
                const double age = hs.now - k->at;
                const uint8_t a = age < killLifeSec - 1.5
                                      ? 255
                                      : static_cast<uint8_t>(255 * std::max(0.0, (killLifeSec - age) / 1.5));
                const std::string line = k->killer.empty()
                                             ? k->victim + tr(" died")
                                             : k->killer + tr("  killed  ") + k->victim +
                                                   (k->weapon.empty() ? std::string() : "  (" + k->weapon + ")");
                const bool mine = k->selfKiller || k->selfVictim;
                const Rect kr{1080, ky, 800, 46};
                d.rect(p.map(kr), withAlpha(rgba(0, 0, 0), static_cast<uint8_t>(a / 2 + 20)), 6);
                if (mine)
                    d.outline(p.map(kr), withAlpha(k->selfKiller ? th.select : th.brass, a), 2.0f, 6);
                p.text(d, {kr.x + 14, ky, kr.w - 28, 46}, line, FontRole::Body,
                       withAlpha(k->selfKiller   ? th.heading
                                 : k->selfVictim ? th.brass
                                                 : th.text,
                                 a),
                       TextAlign::Right, 26);
                ky += 52;
            }
    }
    constexpr float kPartyRowStride = 98;
    if (hs.mode == GameMode::Coop && !hs.scoreboard && !hs.results) { // Co-op: party panel and partner markers
        const size_t n = std::min<size_t>(hs.partners.size(), 7);
        float y = 24;
        for (size_t i = 0; i < n; ++i, y += kPartyRowStride) {
            const HudPartner& q = hs.partners[i];
            const Color sw = q.colour >= 0 ? colourRgba(q.colour) : colourRgba(q.id);
            const Rect row{24, y, 560, 88};
            d.panel(p.map(row), PanelStyle::Inset, withAlpha(th.inset, q.down ? 160 : 225));
            d.rect(p.map({row.x + 10, row.y + 8, 10, row.h - 16}), q.down ? th.textDisabled : sw, 3);
            p.text(d, {row.x + 34, row.y + 2, 400, 34},
                   q.name + (q.character.empty() ? std::string() : "  (" + q.character + ")"), FontRole::Body,
                   q.down ? th.textMuted : th.text, TextAlign::Left, 30);
            const Rect bar{row.x + 34, row.y + 40, 360, 26};
            const float f = std::clamp(q.down ? 0.0f : q.hpFrac, 0.0f, 1.0f);
            if (q.hpKnown || q.down) { // the session does not always know a partner's health: no bar then
                d.rect(p.map(bar), rgba(0, 0, 0, 190), 4);
                if (f > 0)
                    d.rect(p.map({bar.x, bar.y, bar.w * f, bar.h}), f > 0.35f ? th.hp : th.bad, 4);
                d.outline(p.map(bar), withAlpha(th.brassDim, 230), 1.5f, 4);
            }
            if (q.dragonKnown && !q.down) { // mounted: the dragon's own bar under the health
                const Rect db{bar.x, bar.y + 32, 360, 10};
                const float df = std::clamp(q.dragonFrac, 0.0f, 1.0f);
                d.rect(p.map(db), rgba(0, 0, 0, 190), 3);
                if (df > 0)
                    d.rect(p.map({db.x, db.y, db.w * df, db.h}), th.brass, 3);
                d.outline(p.map(db), withAlpha(th.brassDim, 230), 1.0f, 3);
                p.text(d, {db.x + db.w + 8, db.y - 9, 120, 28}, tr("DRAGON"), FontRole::Small, th.brass,
                       TextAlign::Left, 18);
            }
            if (q.down) {
                char b[48];
                if (q.respawnInSec > 0)
                    std::snprintf(b, sizeof b, tr("DOWN  %ds").c_str(), static_cast<int>(std::ceil(q.respawnInSec)));
                else
                    std::snprintf(b, sizeof b, "%s", tr("DOWN").c_str());
                p.text(d, {row.x + 400, row.y + 36, 150, 34}, b, FontRole::Body, th.bad, TextAlign::Left, 30);
            } else if (q.hpKnown) {
                const std::string t = q.hpMax > 0 ? std::to_string(q.hp) + " / " + std::to_string(q.hpMax)
                                                  : std::to_string(static_cast<int>(f * 100 + 0.5f)) + "%";
                p.text(d, {row.x + 404, row.y + 36, 150, 34}, t, FontRole::Body, th.text, TextAlign::Left, 28);
            }
        }
        for (size_t i = 0; i < hs.partners.size(); ++i) {
            const HudPartner& q = hs.partners[i];
            if (!q.markerValid)
                continue;
            const Color sw = q.down ? th.textDisabled : (q.colour >= 0 ? colourRgba(q.colour) : colourRgba(q.id));
            float mx = q.markerX * kDesignW, my = q.markerY * kDesignH;
            const std::string label =
                q.name +
                (q.distance > 0 ? "  " + std::to_string(static_cast<int>(q.distance + 0.5f)) + " m" : std::string());
            if (q.onScreen) { // a diamond above the partner and the name over it
                pxLine(d, p, mx, my - 14, mx + 12, my, sw, 3);
                pxLine(d, p, mx + 12, my, mx, my + 14, sw, 3);
                pxLine(d, p, mx, my + 14, mx - 12, my, sw, 3);
                pxLine(d, p, mx - 12, my, mx, my - 14, sw, 3);
                p.text(d, {mx - 150, my - 52, 300, 30}, label, FontRole::Small, q.down ? th.textMuted : th.text,
                       TextAlign::Center, 21);
            } else { // an arrow on the screen edge pointing to them
                const float a = q.dirDeg * 3.14159265f / 180.0f, dx = std::cos(a), dy = std::sin(a);
                const float tx = std::abs(dx) > 1e-4f ? (kDesignW * 0.5f - 90) / std::abs(dx) : 1e9f;
                const float ty = std::abs(dy) > 1e-4f ? (kDesignH * 0.5f - 90) / std::abs(dy) : 1e9f;
                const float t = std::min(tx, ty);
                mx = kDesignW * 0.5f + dx * t;
                my = kDesignH * 0.5f + dy * t;
                // Not over the party panel (top left): slide along the edge the arrow sits on.
                const float panelR = 24 + 560 + 50, panelB = 24 + kPartyRowStride * static_cast<float>(n) + 40;
                if (n > 0 && mx < panelR && my < panelB) {
                    if (ty <= tx)
                        mx = panelR;
                    else
                        my = panelB;
                }
                const float px_ = -dy, py_ = dx;
                pxLine(d, p, mx + dx * 22, my + dy * 22, mx - dx * 14 + px_ * 16, my - dy * 14 + py_ * 16, sw, 4);
                pxLine(d, p, mx + dx * 22, my + dy * 22, mx - dx * 14 - px_ * 16, my - dy * 14 - py_ * 16, sw, 4);
                pxLine(d, p, mx - dx * 14 + px_ * 16, my - dy * 14 + py_ * 16, mx - dx * 14 - px_ * 16,
                       my - dy * 14 - py_ * 16, sw, 4);
                const bool left = dx > 0.3f; // label towards the screen centre
                const float lx = left ? mx - 330 : (dx < -0.3f ? mx + 40 : mx - 150);
                const float ly = dy > 0.6f ? my - 66 : (dy < -0.6f ? my + 40 : my - 15);
                p.text(d, {lx, ly, 290, 30}, label, FontRole::Small, q.down ? th.textMuted : th.text,
                       left ? TextAlign::Right : (dx < -0.3f ? TextAlign::Left : TextAlign::Center), 21);
            }
        }
    }
    if (hs.eliminated && !hs.results) { // out of lives: watching until the match ends
        d.rect(view, withAlpha(rgba(30, 0, 0), 70));
        d.panel(p.map({460, 330, 1000, 300}), window, withAlpha(th.panelRaised, 240));
        p.text(d, {480, 350, 960, 90}, tr("You are out"), heading, th.heading, TextAlign::Center, 66);
        if (!hs.deathText.empty())
            p.text(d, {480, 440, 960, 44}, hs.deathText, FontRole::Body, th.textMuted, TextAlign::Center, 28);
        p.text(d, {480, 500, 960, 60}, tr("No lives left. Watching until the match ends."), FontRole::Heading, th.brass,
               TextAlign::Center, 34);
        if (!hs.goal.empty())
            p.text(d, {480, 560, 960, 44}, hs.goal, FontRole::Body, th.textMuted, TextAlign::Center, 26);
    } else if (!hs.alive && !hs.results) { // respawn overlay
        d.rect(view, withAlpha(rgba(60, 0, 0), 100));
        d.panel(p.map({460, 330, 1000, 340}), window, withAlpha(th.panelRaised, 240));
        p.text(d, {480, 350, 960, 90}, tr("You were killed"), heading, th.heading, TextAlign::Center, 66);
        if (!hs.deathText.empty())
            p.text(d, {480, 440, 960, 44}, hs.deathText, FontRole::Body, th.textMuted, TextAlign::Center, 28);
        const int secs = std::max(1, static_cast<int>(std::ceil(hs.respawnInSec)));
        if (hs.respawnInSec > 0) {
            p.label(d, {480, 500, 960, 30}, tr("RESPAWNING IN"), th.brass, TextAlign::Center, 18);
            p.text(d, {480, 526, 960, 120}, std::to_string(secs), FontRole::Numeric, th.hudAccent, TextAlign::Center,
                   96);
        } else {
            p.text(d, {480, 540, 960, 60}, tr("Respawning ..."), FontRole::Heading, th.brass, TextAlign::Center, 40);
        }
    }
    // Chat log: bottom left, fading, with a backdrop panel while the input is open.
    std::vector<const HudChatLine*> lines;
    for (const HudChatLine& c : hs.chat)
        if (hs.chatOpen || hs.now - c.at < chatLifeSec)
            lines.push_back(&c);
    if (static_cast<int>(lines.size()) > maxLines)
        lines.erase(lines.begin(), lines.end() - maxLines);
    const float lineH = 42;
    const float chatBottom = hs.chatOpen ? 930.0f : (hs.scoreboard || hs.results) ? 900.0f : 990.0f;
    float y = chatBottom - static_cast<float>(lines.size()) * lineH;
    if (hs.chatOpen && !lines.empty())
        d.panel(p.map({50, y - 10, 1000, static_cast<float>(lines.size()) * lineH + 20}), PanelStyle::Inset,
                withAlpha(th.inset, 150));
    for (const HudChatLine* c : lines) {
        const double age = hs.now - c->at;
        const uint8_t a = hs.chatOpen || age < chatLifeSec - 1.5
                              ? 255
                              : static_cast<uint8_t>(255 * std::max(0.0, (chatLifeSec - age) / 1.5));
        d.rect(p.map({60, y, 980, lineH - 4}), withAlpha(rgba(0, 0, 0), static_cast<uint8_t>(a / 3)), 4);
        if (c->who.empty()) {
            p.text(d, {76, y, 950, lineH - 4}, c->text, FontRole::Body, withAlpha(th.textMuted, a), TextAlign::Left,
                   26);
        } else {
            const float nw = p.textWidth(c->who + ": ", FontRole::Body, 26);
            p.text(d, {76, y, nw + 4, lineH - 4}, c->who + ": ", FontRole::Body, withAlpha(th.hudAccent, a),
                   TextAlign::Left, 26);
            p.text(d, {76 + nw, y, 950 - nw, lineH - 4}, c->text, FontRole::Body, withAlpha(th.text, a),
                   TextAlign::Left, 26);
        }
        y += lineH;
    }
    if (hs.chatOpen) {
        d.panel(p.map({50, 940, 1000, 60}), PanelStyle::Inset, withAlpha(th.inset, 240));
        d.outline(p.map({50, 940, 1000, 60}), th.select, 2.0f);
        p.text(d, {70, 940, 960, 60},
               tr("Say: ") + hs.chatInput + ((static_cast<long long>(hs.now * 2) & 1) ? "_" : " "), FontRole::Body,
               th.text, TextAlign::Left, 28);
    }
    return d;
}

} // namespace gameui::mp
