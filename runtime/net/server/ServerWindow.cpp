// The dedicated server's window: status, players (kick), match controls, the next match's game type and level, every
// setting, and the server log with a command line. Win32 + Direct3D 11 + Dear ImGui. It never touches the MatchServer:
// each action is a console command line posted to ServerHost (the same commands the text console takes), and what it
// shows comes from ServerHost::snapshot() / logSince(). See docs/reference/netcode.md "Dedicated server".
#include "ServerWindow.h"

#include "ServerHost.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d11.h>
#include <windows.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace drakan::server {

namespace {

#include "gelasio/gelasio_bold.inc"
#include "gelasio/gelasio_regular.inc"

// ---- palette: the game's dark leather and brass
const ImVec4 kGold(0.89f, 0.72f, 0.31f, 1.0f);
const ImVec4 kGoldDim(0.62f, 0.49f, 0.20f, 1.0f);
const ImVec4 kCream(0.93f, 0.87f, 0.73f, 1.0f);
const ImVec4 kMuted(0.62f, 0.56f, 0.45f, 1.0f);
const ImVec4 kBgDeep(0.060f, 0.046f, 0.034f, 1.0f);
const ImVec4 kPanel(0.110f, 0.084f, 0.060f, 1.0f);
const ImVec4 kPanelHi(0.175f, 0.132f, 0.092f, 1.0f);
const ImVec4 kPanelAct(0.280f, 0.205f, 0.115f, 1.0f);
const ImVec4 kRed(0.90f, 0.36f, 0.28f, 1.0f);
const ImVec4 kGreen(0.52f, 0.80f, 0.40f, 1.0f);
const ImVec4 kAmber(0.95f, 0.66f, 0.22f, 1.0f);

struct Fonts {
    ImFont* body = nullptr;
    ImFont* bold = nullptr;
    ImFont* title = nullptr;
    ImFont* big = nullptr;
    ImFont* mono = nullptr;
};

struct ModeOption {
    std::string label, arg; // arg: what `mode` takes
    bool custom = false;
};

struct Window {
    ServerHost& host;
    HWND hwnd = nullptr;
    Fonts fonts;
    float scale = 1.0f;
    HostSnapshot snap;

    // log
    uint64_t logSeq = 0;
    std::deque<LogLine> lines;
    bool scrollToEnd = true;
    char command[512] = {};
    std::vector<std::string> history;
    int historyPos = -1;
    bool focusCommand = false;

    // players
    char message[256] = {};
    net::PlayerId kickId = 0;
    std::string kickName;
    char kickReason[128] = {};
    bool openKick = false;

    // next match
    bool nextInit = false;
    std::string nextMode, nextLevel; // `mode` argument and level ("" = first that fits)
    std::string nextModeBase, nextLevelBase;

    // settings
    std::map<std::string, std::string> edit, editBase;
    bool showPassword = false;

    // closing
    bool askClose = false;
    bool closing = false;

    // window self test (DRAKAN_SERVER_WINDOW_SELFTEST="kick=<name>;close=<seconds>"): drives the same actions as the
    // buttons, for the dedicated server harness's screenshots.
    std::string testKick, testTab;
    double testKickAt = -1.0, testCloseAfter = -1.0, testStart = 0.0;

    explicit Window(ServerHost& h) : host(h) {}

    void post(const std::string& line, bool echo = true) {
        if (echo)
            host.log(LogLine::Echo, "> " + line);
        host.post(line);
    }
};

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s)
        out += c == '"' ? '\'' : c;
    return out + "\"";
}

void helpMarker(const char* text) {
    ImGui::SameLine();
    ImGui::TextColored(kGoldDim, "(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void tooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool button(const char* label, bool enabled = true, const char* why = nullptr, ImVec2 size = ImVec2(0, 0)) {
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::Button(label, size);
    ImGui::EndDisabled();
    if (why)
        tooltip(why);
    return pressed && enabled;
}

void heading(Window& w, const char* text) {
    ImGui::PushFont(w.fonts.bold);
    ImGui::TextColored(kGold, "%s", text);
    ImGui::PopFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y),
                                        ImGui::GetColorU32(ImVec4(kGoldDim.x, kGoldDim.y, kGoldDim.z, 0.45f)),
                                        std::max(1.0f, w.scale));
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
}

std::string settingValue(const HostSnapshot& s, const std::string& key) {
    for (const auto& kv : s.settings)
        if (kv.first == key)
            return kv.second;
    return {};
}

std::vector<ModeOption> modeOptions(const HostSnapshot& s) {
    std::vector<ModeOption> out = {{"Co-op campaign", "coop"}, {"Deathmatch", "dm"}, {"Team deathmatch", "tdm"}};
    for (const auto& m : s.modes)
        out.push_back({m.name + "  (" + m.id + ")", m.id, true});
    return out;
}

// Levels or maps that fit the `mode` argument: display name and value.
std::vector<std::string> levelOptions(const HostSnapshot& s, const std::string& mode) {
    std::vector<std::string> out;
    if (mode == "coop")
        return s.campaignLevels;
    for (const auto& m : s.maps) {
        const bool fits = mode == "dm"    ? m.dm
                          : mode == "tdm" ? m.tdm
                                          : std::find(m.modes.begin(), m.modes.end(), mode) != m.modes.end();
        if (fits)
            out.push_back(m.name);
    }
    return out;
}

// ---- style -----------------------------------------------------------------------------------------------------

void applyStyle(float scale) {
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowPadding = ImVec2(14, 12);
    st.FramePadding = ImVec2(9, 5);
    st.ItemSpacing = ImVec2(10, 7);
    st.ItemInnerSpacing = ImVec2(7, 5);
    st.CellPadding = ImVec2(8, 5);
    st.ScrollbarSize = 13;
    st.WindowRounding = 0;
    st.ChildRounding = 4;
    st.FrameRounding = 3;
    st.PopupRounding = 4;
    st.GrabRounding = 3;
    st.TabRounding = 3;
    st.ScrollbarRounding = 6;
    st.WindowBorderSize = 0;
    st.ChildBorderSize = 1;
    st.FrameBorderSize = 1;
    st.TabBorderSize = 0;
    st.ScaleAllSizes(scale);
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = kCream;
    c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.40f, 0.33f, 1.0f);
    c[ImGuiCol_WindowBg] = kBgDeep;
    c[ImGuiCol_ChildBg] = kPanel;
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.075f, 0.055f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.36f, 0.27f, 0.14f, 0.65f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = ImVec4(0.075f, 0.057f, 0.040f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = kPanelHi;
    c[ImGuiCol_FrameBgActive] = kPanelAct;
    c[ImGuiCol_TitleBg] = kPanel;
    c[ImGuiCol_TitleBgActive] = kPanelHi;
    c[ImGuiCol_MenuBarBg] = kPanel;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.15f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.36f, 0.27f, 0.14f, 0.8f);
    c[ImGuiCol_ScrollbarGrabHovered] = kGoldDim;
    c[ImGuiCol_ScrollbarGrabActive] = kGold;
    c[ImGuiCol_CheckMark] = kGold;
    c[ImGuiCol_SliderGrab] = kGoldDim;
    c[ImGuiCol_SliderGrabActive] = kGold;
    c[ImGuiCol_Button] = ImVec4(0.25f, 0.18f, 0.10f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.40f, 0.29f, 0.14f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.52f, 0.38f, 0.16f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.25f, 0.18f, 0.10f, 0.8f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.36f, 0.26f, 0.13f, 0.9f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.45f, 0.33f, 0.15f, 1.0f);
    c[ImGuiCol_Separator] = ImVec4(0.36f, 0.27f, 0.14f, 0.6f);
    c[ImGuiCol_Tab] = ImVec4(0.14f, 0.105f, 0.072f, 1.0f);
    c[ImGuiCol_TabHovered] = ImVec4(0.40f, 0.29f, 0.14f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.30f, 0.22f, 0.11f, 1.0f);
    c[ImGuiCol_TabSelectedOverline] = kGold;
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.16f, 0.12f, 0.08f, 1.0f);
    c[ImGuiCol_TableBorderStrong] = ImVec4(0.36f, 0.27f, 0.14f, 0.7f);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.28f, 0.21f, 0.12f, 0.5f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 0.9f, 0.7f, 0.03f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.55f, 0.40f, 0.15f, 0.5f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_NavCursor] = kGold;
}

void loadFonts(Fonts& f, float scale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    f.body = io.Fonts->AddFontFromMemoryCompressedBase85TTF(GelasioRegular_compressed_data_base85, 17.0f * scale, &cfg);
    f.bold = io.Fonts->AddFontFromMemoryCompressedBase85TTF(GelasioBold_compressed_data_base85, 17.0f * scale, &cfg);
    f.big = io.Fonts->AddFontFromMemoryCompressedBase85TTF(GelasioBold_compressed_data_base85, 21.0f * scale, &cfg);
    f.title = io.Fonts->AddFontFromMemoryCompressedBase85TTF(GelasioBold_compressed_data_base85, 30.0f * scale, &cfg);
    // The log lines up its columns: a fixed width face (Consolas ships with Windows).
    char windir[MAX_PATH] = {};
    GetWindowsDirectoryA(windir, MAX_PATH);
    const std::string consolas = std::string(windir) + "\\Fonts\\consola.ttf";
    f.mono = GetFileAttributesA(consolas.c_str()) != INVALID_FILE_ATTRIBUTES
                 ? io.Fonts->AddFontFromFileTTF(consolas.c_str(), 15.0f * scale)
                 : nullptr;
    if (!f.mono) {
        ImFontConfig d;
        d.SizePixels = 13.0f * scale;
        f.mono = io.Fonts->AddFontDefault(&d);
    }
    io.FontDefault = f.body;
}

// ---- panels ----------------------------------------------------------------------------------------------------

void drawHeader(Window& w) {
    const HostSnapshot& s = w.snap;
    const float pad = 14 * w.scale;
    ImGui::BeginChild("header", ImVec2(0, 84 * w.scale), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(pad, 8 * w.scale));
    ImGui::BeginGroup();
    ImGui::PushFont(w.fonts.title);
    ImGui::TextColored(kGold, "Drakan Server");
    ImGui::PopFont();
    const std::string name = settingValue(s, "name");
    ImGui::TextColored(kMuted, "%s", name.empty() ? "(no name)" : name.c_str());
    ImGui::EndGroup();

    // State plate
    ImGui::SameLine(0, 36 * w.scale);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
    ImGui::PushFont(w.fonts.big);
    if (s.listening) {
        ImGui::TextColored(kGreen, "Running");
        ImGui::SameLine();
        std::string phase = s.phase;
        if (!phase.empty())
            phase[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(phase[0])));
        ImGui::TextColored(kCream, "  %s", phase.c_str());
    } else {
        ImGui::TextColored(kRed, "Stopped");
    }
    ImGui::PopFont();
    if (s.listening) {
        const unsigned long long sec = s.uptimeMs / 1000;
        std::string what = s.modeText;
        if (!s.modeId.empty())
            what += " (" + s.modeId + ")";
        ImGui::TextColored(kMuted, "%s on %s   |   %zu / %u players   |   up %llu:%02llu:%02llu", what.c_str(),
                           s.level.c_str(), s.playerCount, s.maxPlayers, sec / 3600, sec / 60 % 60, sec % 60);
    } else {
        ImGui::TextColored(kMuted, "%s",
                           s.listenError.empty() ? "Press Start to open the server." : s.listenError.c_str());
    }
    ImGui::EndGroup();

    // Start / stop, right aligned
    const float bw = 150 * w.scale;
    ImGui::SameLine(ImGui::GetWindowWidth() - bw - pad);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, 10 * w.scale));
    if (s.listening) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.14f, 0.10f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.58f, 0.20f, 0.14f, 1.0f));
        if (ImGui::Button("Stop server", ImVec2(bw, 34 * w.scale)))
            w.post("server stop");
        ImGui::PopStyleColor(2);
        tooltip("Tells the players and closes the port. The window stays open; Start opens it again.");
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.34f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.46f, 0.18f, 1.0f));
        if (ImGui::Button("Start server", ImVec2(bw, 34 * w.scale)))
            w.post("server start");
        ImGui::PopStyleColor(2);
        tooltip("Opens the server with the current settings.");
    }
    ImGui::EndGroup();
    ImGui::EndChild();

    // Join line
    ImGui::Dummy(ImVec2(0, 2 * w.scale));
    if (s.listening) {
        ImGui::TextColored(kMuted, "Players join at");
        if (s.addresses.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kCream, "this PC's address, port %u", s.port);
        }
        // Three fit on the line; the rest are in the tooltip of "more".
        const size_t shown = std::min<size_t>(s.addresses.size(), 3);
        for (size_t i = 0; i < shown; ++i) {
            ImGui::SameLine();
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushFont(w.fonts.bold);
            ImGui::TextColored(kGold, "%s", s.addresses[i].c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy"))
                ImGui::SetClipboardText(s.addresses[i].c_str());
            tooltip("Copy the address. Players type it in Multiplayer > Join Game > Add Server. Players on the same "
                    "network also find the server in the LAN list.");
            ImGui::PopID();
        }
        if (shown < s.addresses.size()) {
            ImGui::SameLine();
            ImGui::TextColored(kMuted, "+%zu more", s.addresses.size() - shown);
            std::string rest;
            for (size_t i = shown; i < s.addresses.size(); ++i)
                rest += s.addresses[i] + "\n";
            tooltip(("Other addresses of this PC (VPN, virtual network cards):\n" + rest).c_str());
        }
        if (s.changesWaiting) {
            ImGui::SameLine(0, 24 * w.scale);
            ImGui::TextColored(kAmber, "New match settings apply when this match is over.");
        }
        if (s.restartNeeded) {
            ImGui::SameLine(0, 24 * w.scale);
            ImGui::TextColored(kAmber, "Stop and start the server to use the new port or network settings.");
        }
    } else {
        ImGui::TextColored(kMuted, "The server is not open to players.");
    }
}

void drawPlayers(Window& w) {
    const HostSnapshot& s = w.snap;
    const bool coop = s.modeText == "co-op";
    if (s.players.empty()) {
        ImGui::Dummy(ImVec2(0, 20 * w.scale));
        ImGui::TextColored(kMuted, s.listening
                                       ? "No players yet. Players join from Multiplayer > Join Game in the game."
                                       : "The server is stopped.");
    } else {
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingStretchProp |
                                      ImGuiTableFlags_ScrollY;
        const float h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.2f;
        if (ImGui::BeginTable("players", 9, flags, ImVec2(0, std::max(h, 120 * w.scale)))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 34 * w.scale);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("Team", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("Ready", ImGuiTableColumnFlags_WidthStretch, 0.9f);
            ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthStretch, 0.9f);
            ImGui::TableSetupColumn("Kills / deaths", ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Role", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 70 * w.scale);
            ImGui::TableHeadersRow();
            for (const PlayerRow& p : s.players) {
                ImGui::PushID(static_cast<int>(p.id));
                ImGui::TableNextRow(0, 30 * w.scale);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(kMuted, "%u", p.id);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::PushFont(w.fonts.bold);
                ImGui::TextUnformatted(p.name.c_str());
                ImGui::PopFont();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(p.team.c_str());
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(p.ready ? kGreen : kMuted, p.ready ? "Ready" : "Not ready");
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::Text("%d", p.score);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::Text("%u / %u", p.kills, p.deaths);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (p.pingMs == net::kPingUnknown)
                    ImGui::TextColored(kMuted, "...");
                else
                    ImGui::TextColored(p.pingMs < 80 ? kGreen : p.pingMs < 180 ? kAmber : kRed, "%u ms", p.pingMs);
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                std::string role = p.host ? "Host" : "";
                if (p.worldOwner)
                    role += role.empty() ? "World owner" : ", world owner";
                ImGui::TextColored(kGoldDim, "%s", role.c_str());
                if (!role.empty())
                    tooltip(coop
                                ? "Host: connected the longest. World owner: runs the level's creatures for everybody; "
                                  "when that player leaves, the next one takes over."
                                : "Host: connected the longest (may kick and choose on the results screen when "
                                  "host-kick is on).");
                ImGui::TableNextColumn();
                if (ImGui::Button("Kick", ImVec2(-1, 0))) {
                    w.kickId = p.id;
                    w.kickName = p.name;
                    w.kickReason[0] = 0;
                    w.openKick = true;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }
    // Message to everybody
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kMuted, "Message to every player");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 90 * w.scale);
    const bool enter = ImGui::InputTextWithHint("##say", "Type a message and press Enter", w.message, sizeof w.message,
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((button("Send", s.listening && w.message[0], nullptr, ImVec2(-1, 0)) || enter) && w.message[0] && s.listening) {
        w.post(std::string("say ") + w.message);
        w.message[0] = 0;
        ImGui::SetKeyboardFocusHere(-1);
    }
}

void drawMatch(Window& w) {
    const HostSnapshot& s = w.snap;
    const bool on = s.listening;
    const bool lobby = s.phase == "lobby", playing = s.phase == "playing" || s.phase == "loading",
               results = s.phase == "results";
    const bool coop = s.modeText == "co-op";
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    ImGui::BeginChild("now", ImVec2(half, 0), ImGuiChildFlags_Borders);
    heading(w, "This match");
    if (!on) {
        ImGui::TextColored(kMuted, "The server is stopped.");
    } else {
        ImGui::PushFont(w.fonts.big);
        std::string phase = s.phase;
        phase[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(phase[0])));
        ImGui::TextColored(kCream, "%s", phase.c_str());
        ImGui::PopFont();
        if (!s.countdown.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kAmber, "  %s", s.countdown.c_str());
        }
        ImGui::TextColored(kMuted, "Game type");
        ImGui::SameLine(130 * w.scale);
        std::string type = s.modeText;
        if (!type.empty())
            type[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(type[0])));
        ImGui::Text("%s%s", type.c_str(), s.modeId.empty() ? "" : (" (" + s.modeId + ")").c_str());
        ImGui::TextColored(kMuted, coop ? "Level" : "Map");
        ImGui::SameLine(130 * w.scale);
        ImGui::TextWrapped("%s", s.level.c_str());
        ImGui::TextColored(kMuted, "Players");
        ImGui::SameLine(130 * w.scale);
        ImGui::Text("%zu of %u", s.playerCount, s.maxPlayers);
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        const ImVec2 bs(ImGui::GetContentRegionAvail().x * 0.5f - ImGui::GetStyle().ItemSpacing.x * 0.5f, 34 * w.scale);
        if (button("Start match now", lobby && s.playerCount > 0,
                   "Start from the lobby now (with the start countdown), without waiting for Ready.", bs))
            w.post("start");
        ImGui::SameLine();
        if (button("End match", playing, "End the running match; the results screen shows.", bs))
            w.post("end");
        if (button("Restart match", playing || results, "End the match and play the same level or map again.", bs))
            w.post("restart");
        ImGui::SameLine();
        if (button("Next map", !coop && (lobby || results),
                   coop ? "Co-op plays the campaign: choose the level under Next match."
                        : "Move on to the next map of the list that fits the game type.",
                   bs))
            w.post("nextmap");
        if (button("Rematch", results, "Results screen: the same map and rules again.", bs))
            w.post("rematch");
        ImGui::SameLine();
        if (button("Back to lobby", results, "Results screen: everybody returns to the lobby.", bs))
            w.post("lobby");
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("next", ImVec2(0, 0), ImGuiChildFlags_Borders);
    heading(w, "Next match");
    // What the settings say now (the editor follows them until the admin picks something).
    std::string curMode = settingValue(s, "game-mode");
    if (curMode.empty())
        curMode = settingValue(s, "mode");
    const std::string curLevel = settingValue(s, "level");
    if (!w.nextInit || (w.nextMode == w.nextModeBase && w.nextLevel == w.nextLevelBase)) {
        w.nextMode = w.nextModeBase = curMode;
        w.nextLevel = w.nextLevelBase = curLevel;
        w.nextInit = true;
    }
    const std::vector<ModeOption> modes = modeOptions(s);
    std::string modeLabel = w.nextMode;
    for (const ModeOption& m : modes)
        if (m.arg == w.nextMode)
            modeLabel = m.label;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kMuted, "Game type");
    ImGui::SameLine(130 * w.scale);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##mode", modeLabel.c_str())) {
        for (size_t i = 0; i < modes.size(); ++i) {
            if (i == 3)
                ImGui::SeparatorText("Custom game modes");
            if (ImGui::Selectable(modes[i].label.c_str(), modes[i].arg == w.nextMode)) {
                if (w.nextMode != modes[i].arg)
                    w.nextLevel.clear();
                w.nextMode = modes[i].arg;
            }
            if (modes[i].custom)
                for (const auto& m : s.modes)
                    if (m.id == modes[i].arg && !m.description.empty())
                        tooltip(m.description.c_str());
        }
        ImGui::EndCombo();
    }
    const std::vector<std::string> levels = levelOptions(s, w.nextMode);
    const bool nextCoop = w.nextMode == "coop";
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kMuted, nextCoop ? "Start level" : "Map");
    ImGui::SameLine(130 * w.scale);
    ImGui::SetNextItemWidth(-1);
    const std::string levelLabel =
        w.nextLevel.empty() ? (nextCoop ? "First level of the campaign" : "First map that fits") : w.nextLevel;
    if (ImGui::BeginCombo("##level", levelLabel.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable(nextCoop ? "First level of the campaign" : "First map that fits", w.nextLevel.empty()))
            w.nextLevel.clear();
        for (const std::string& l : levels)
            if (ImGui::Selectable(l.c_str(), l == w.nextLevel))
                w.nextLevel = l;
        ImGui::EndCombo();
    }
    if (!nextCoop && levels.empty())
        ImGui::TextColored(kRed, "No map fits this game type.");
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "%s",
                       !on     ? "Used when the server starts."
                       : lobby ? "The lobby is showing: the change applies at once."
                               : "Applies when the current match is over.");
    ImGui::PopTextWrapPos();
    const bool changed = w.nextMode != w.nextModeBase || w.nextLevel != w.nextLevelBase;
    if (button("Apply", changed, nullptr, ImVec2(120 * w.scale, 32 * w.scale))) {
        w.post("mode " + w.nextMode + (w.nextLevel.empty() ? "" : " " + w.nextLevel));
        w.nextModeBase = w.nextMode; // follow the settings again once the host took it
        w.nextLevelBase = w.nextLevel;
        w.nextInit = false;
    }
    ImGui::SameLine();
    if (button("Undo", changed, nullptr, ImVec2(120 * w.scale, 32 * w.scale)))
        w.nextInit = false;
    ImGui::Dummy(ImVec2(0, 8 * w.scale));
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "Limits, player slots and the start rules are under Settings. Save there to keep "
                               "the changes in server.ini.");
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
}

void drawSettings(Window& w) {
    const HostSnapshot& s = w.snap;
    // Keep untouched fields in step with the host.
    for (const auto& [key, value] : s.settings) {
        auto it = w.edit.find(key);
        if (it == w.edit.end() || it->second == w.editBase[key]) {
            w.edit[key] = value;
            w.editBase[key] = value;
        } else {
            w.editBase[key] = value;
        }
    }
    std::vector<std::string> changed;
    for (const auto& [key, value] : s.settings)
        if (w.edit[key] != value)
            changed.push_back(key);

    // Toolbar
    if (button("Apply changes", !changed.empty(),
               "Use the edited settings. Each one applies now, at the next match "
               "or after a restart, as its badge says.",
               ImVec2(150 * w.scale, 0))) {
        for (const std::string& k : changed)
            w.post("set " + k + " " + quoted(w.edit[k]));
    }
    ImGui::SameLine();
    if (button("Undo changes", !changed.empty(), nullptr, ImVec2(140 * w.scale, 0)))
        for (const std::string& k : changed)
            w.edit[k] = settingValue(s, k);
    ImGui::SameLine();
    if (button("Save to file", changed.empty(),
               changed.empty() ? "Write these settings to the settings file, keeping "
                                 "its comments."
                               : "Apply or undo the edits first.",
               ImVec2(130 * w.scale, 0)))
        w.post("save");
    ImGui::SameLine();
    if (button("Reload file", true, "Read the settings file again (edits not saved are lost).",
               ImVec2(120 * w.scale, 0)))
        w.post("load");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(s.unsaved ? kAmber : kMuted, "%s%s", s.configPath.empty() ? "server.ini" : s.configPath.c_str(),
                       s.unsaved ? "  (not saved)" : "");

    ImGui::BeginChild("settings", ImVec2(0, 0), ImGuiChildFlags_Borders);
    std::string group;
    const float labelW = 250 * w.scale;
    for (const SettingInfo& info : serverSettings()) {
        if (group != info.group) {
            if (!group.empty())
                ImGui::Dummy(ImVec2(0, 8 * w.scale));
            group = info.group;
            heading(w, info.group);
        }
        ImGui::PushID(info.key);
        std::string& v = w.edit[info.key];
        const bool dirty = v != settingValue(s, info.key);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(dirty ? kGold : kCream, "%s", info.label);
        helpMarker(
            (std::string(info.help) + "\n\nserver.ini: " + info.key + "    console: set " + info.key + " <value>")
                .c_str());
        ImGui::SameLine(labelW);
        const float badgeW = 110 * w.scale;
        const float fieldW = std::min(ImGui::GetContentRegionAvail().x - badgeW - 20 * w.scale, 620 * w.scale);
        const float badgeX = labelW + fieldW + 20 * w.scale;
        ImGui::SetNextItemWidth(fieldW);
        char buf[512];
        std::snprintf(buf, sizeof buf, "%s", v.c_str());
        switch (info.kind) {
            case SettingKind::Switch: {
                bool b = v == "yes" || v == "1" || v == "true" || v == "on";
                if (ImGui::Checkbox("##v", &b))
                    v = b ? "yes" : "no";
                break;
            }
            case SettingKind::Mode: {
                static const char* const kIds[] = {"coop", "dm", "tdm"};
                static const char* const kNames[] = {"Co-op campaign", "Deathmatch", "Team deathmatch"};
                const char* cur = v.c_str();
                for (int i = 0; i < 3; ++i)
                    if (v == kIds[i])
                        cur = kNames[i];
                if (ImGui::BeginCombo("##v", cur)) {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::Selectable(kNames[i], v == kIds[i]))
                            v = kIds[i];
                    ImGui::EndCombo();
                }
                break;
            }
            case SettingKind::GameMode: {
                if (ImGui::BeginCombo("##v", v.empty() ? "Standard match" : v.c_str())) {
                    if (ImGui::Selectable("Standard match", v.empty()))
                        v.clear();
                    for (const auto& m : s.modes)
                        if (ImGui::Selectable((m.name + "  (" + m.id + ")").c_str(), v == m.id))
                            v = m.id;
                    ImGui::EndCombo();
                }
                break;
            }
            case SettingKind::Level: {
                const float comboW = ImGui::GetFrameHeight();
                ImGui::SetNextItemWidth(fieldW - comboW);
                if (ImGui::InputTextWithHint("##v", "first level or map", buf, sizeof buf))
                    v = buf;
                ImGui::SameLine(0, 0);
                ImGui::SetNextItemWidth(comboW);
                if (ImGui::BeginCombo("##pick", "", ImGuiComboFlags_NoPreview | ImGuiComboFlags_HeightLarge)) {
                    const std::string mode = w.edit["game-mode"].empty() ? w.edit["mode"] : w.edit["game-mode"];
                    for (const std::string& l : levelOptions(s, mode))
                        if (ImGui::Selectable(l.c_str(), l == v))
                            v = l;
                    ImGui::EndCombo();
                }
                break;
            }
            case SettingKind::Secret: {
                const float showW = 90 * w.scale;
                ImGui::SetNextItemWidth(fieldW - showW);
                if (ImGui::InputTextWithHint("##v", "open to everybody", buf, sizeof buf,
                                             w.showPassword ? 0 : ImGuiInputTextFlags_Password))
                    v = buf;
                ImGui::SameLine();
                ImGui::Checkbox("Show", &w.showPassword);
                break;
            }
            case SettingKind::Number:
                if (ImGui::InputTextWithHint("##v", info.defaultValue, buf, sizeof buf,
                                             ImGuiInputTextFlags_CharsDecimal))
                    v = buf;
                break;
            case SettingKind::Decimal:
                if (ImGui::InputTextWithHint("##v", info.defaultValue, buf, sizeof buf,
                                             ImGuiInputTextFlags_CharsScientific))
                    v = buf;
                break;
            default:
                if (ImGui::InputTextWithHint("##v", *info.defaultValue ? info.defaultValue : "(none)", buf, sizeof buf))
                    v = buf;
                break;
        }
        ImGui::SameLine(badgeX);
        ImGui::AlignTextToFramePadding();
        const ImVec4 badge = info.apply == SettingApply::Restart ? kAmber
                             : info.apply == SettingApply::Now   ? kGreen
                                                                 : kGoldDim;
        ImGui::TextColored(badge, "%s",
                           info.apply == SettingApply::Restart ? "restart"
                           : info.apply == SettingApply::Now   ? "now"
                                                               : "next match");
        tooltip(info.apply == SettingApply::Restart ? "Takes effect when the server is stopped and started again."
                : info.apply == SettingApply::Now   ? "Takes effect at once."
                                                    : "Takes effect in the lobby: at once when the lobby is showing, "
                                                      "else when the current match is over.");
        ImGui::PopID();
    }
    ImGui::EndChild();
}

int commandCallback(ImGuiInputTextCallbackData* data) {
    Window& w = *static_cast<Window*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && !w.history.empty()) {
        const int n = static_cast<int>(w.history.size());
        if (data->EventKey == ImGuiKey_UpArrow)
            w.historyPos = w.historyPos < 0 ? n - 1 : std::max(0, w.historyPos - 1);
        else if (data->EventKey == ImGuiKey_DownArrow)
            w.historyPos = w.historyPos < 0 ? -1 : (w.historyPos + 1 >= n ? -1 : w.historyPos + 1);
        data->DeleteChars(0, data->BufTextLen);
        if (w.historyPos >= 0)
            data->InsertChars(0, w.history[static_cast<size_t>(w.historyPos)].c_str());
    } else if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {
        // Tab completes a command name.
        std::string word(data->Buf, data->Buf + data->CursorPos);
        if (word.find(' ') == std::string::npos && !word.empty()) {
            std::vector<std::string> hits;
            for (const CommandInfo& c : serverCommands())
                if (std::string(c.name).rfind(word, 0) == 0)
                    hits.push_back(c.name);
            if (hits.size() == 1) {
                data->DeleteChars(0, data->CursorPos);
                data->InsertChars(0, (hits[0] + " ").c_str());
            } else if (hits.size() > 1) {
                std::string list;
                for (const std::string& h : hits)
                    list += h + "  ";
                w.host.log(LogLine::Reply, list);
            }
        }
    }
    return 0;
}

void drawConsole(Window& w, float height) {
    for (LogLine& l : w.host.logSince(w.logSeq)) {
        w.logSeq = l.seq;
        w.lines.push_back(std::move(l));
        if (w.lines.size() > 4000)
            w.lines.pop_front();
    }
    ImGui::BeginChild("console", ImVec2(0, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushFont(w.fonts.bold);
    ImGui::TextColored(kGold, "Server log");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextColored(kMuted, "  Type a command below (help lists them, Tab completes, Up / Down recall).");
    ImGui::SameLine(ImGui::GetWindowWidth() - 90 * w.scale);
    if (ImGui::SmallButton("Clear"))
        w.lines.clear();
    const float inputH = ImGui::GetFrameHeightWithSpacing() + 4 * w.scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.035f, 0.027f, 0.020f, 1.0f));
    ImGui::BeginChild("log", ImVec2(0, -inputH), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushFont(w.fonts.mono);
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(w.lines.size()));
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const LogLine& l = w.lines[static_cast<size_t>(i)];
            const ImVec4 col = l.kind == LogLine::Error   ? kRed
                               : l.kind == LogLine::Echo  ? kGold
                               : l.kind == LogLine::Reply ? kCream
                                                          : ImVec4(0.78f, 0.73f, 0.62f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted(l.text.c_str());
            ImGui::PopStyleColor();
        }
    ImGui::PopFont();
    if (w.scrollToEnd || ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4)
        ImGui::SetScrollHereY(1.0f);
    w.scrollToEnd = false;
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::PushFont(w.fonts.mono);
    ImGui::SetNextItemWidth(-1);
    if (w.focusCommand) {
        ImGui::SetKeyboardFocusHere();
        w.focusCommand = false;
    }
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory |
                                      ImGuiInputTextFlags_CallbackCompletion;
    if (ImGui::InputTextWithHint("##command",
                                 "> status, players, kick <id> [reason], say <text>, set <setting> <value>", w.command,
                                 sizeof w.command, flags, commandCallback, &w)) {
        const std::string line = w.command;
        if (!line.empty()) {
            w.post(line);
            if (w.history.empty() || w.history.back() != line)
                w.history.push_back(line);
        }
        w.historyPos = -1;
        w.command[0] = 0;
        w.scrollToEnd = true;
        w.focusCommand = true;
    }
    ImGui::PopFont();
    ImGui::EndChild();
}

void drawPopups(Window& w) {
    if (w.openKick) {
        ImGui::OpenPopup("Kick player");
        w.openKick = false;
    }
    ImGui::SetNextWindowSize(ImVec2(460 * w.scale, 0));
    if (ImGui::BeginPopupModal("Kick player", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Remove ");
        ImGui::SameLine(0, 0);
        ImGui::PushFont(w.fonts.bold);
        ImGui::TextColored(kGold, "%s", w.kickName.c_str());
        ImGui::PopFont();
        ImGui::SameLine(0, 0);
        ImGui::Text(" from the server?");
        ImGui::TextColored(kMuted, "They can join again; set a password to keep people out.");
        ImGui::Dummy(ImVec2(0, 4 * w.scale));
        ImGui::TextColored(kMuted, "Reason (optional, every player sees it)");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##reason", w.kickReason, sizeof w.kickReason);
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        const bool test = !w.testKick.empty() && w.testKickAt >= 0 && ImGui::GetTime() >= w.testKickAt;
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.14f, 0.10f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.58f, 0.20f, 0.14f, 1.0f));
        if (ImGui::Button("Kick", ImVec2(140 * w.scale, 0)) || test) {
            w.post("kick " + std::to_string(w.kickId) + (w.kickReason[0] ? std::string(" ") + w.kickReason : ""));
            w.testKick.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(140 * w.scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (w.askClose) {
        ImGui::OpenPopup("Close the server?");
        w.askClose = false;
    }
    ImGui::SetNextWindowSize(ImVec2(460 * w.scale, 0));
    if (ImGui::BeginPopupModal("Close the server?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%zu player(s) are connected. Closing tells them the server is shutting down.",
                           w.snap.playerCount);
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        if (ImGui::Button("Close the server", ImVec2(170 * w.scale, 0))) {
            w.closing = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep running", ImVec2(150 * w.scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void selfTest(Window& w) {
    if (!w.testKick.empty() && w.testKickAt < 0) {
        for (const PlayerRow& p : w.snap.players)
            if (p.name == w.testKick) {
                w.kickId = p.id;
                w.kickName = p.name;
                std::snprintf(w.kickReason, sizeof w.kickReason, "%s", "window test");
                w.openKick = true;
                w.testKickAt = ImGui::GetTime() + 3.0; // the dialog stays up for a screenshot, then Kick
            }
    }
    if (w.testCloseAfter >= 0 && ImGui::GetTime() - w.testStart >= w.testCloseAfter)
        w.closing = true;
}

void drawFrame(Window& w) {
    w.snap = w.host.snapshot();
    selfTest(w);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Drakan Server", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    drawHeader(w);
    ImGui::Dummy(ImVec2(0, 2 * w.scale));
    const float consoleH = std::max(180 * w.scale, ImGui::GetContentRegionAvail().y * 0.36f);
    ImGui::BeginChild("body", ImVec2(0, -consoleH - ImGui::GetStyle().ItemSpacing.y), ImGuiChildFlags_None);
    if (ImGui::BeginTabBar("tabs")) {
        char playersTab[48];
        std::snprintf(playersTab, sizeof playersTab, "Players (%zu)###players", w.snap.players.size());
        if (ImGui::BeginTabItem(playersTab)) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawPlayers(w);
            ImGui::EndTabItem();
        }
        const auto pick = [&](const char* tab) {
            return w.testTab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };
        if (ImGui::BeginTabItem("Match", nullptr, pick("match"))) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawMatch(w);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Settings", nullptr, pick("settings"))) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawSettings(w);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        w.testTab.clear();
    }
    ImGui::EndChild();
    drawConsole(w, consoleH);
    drawPopups(w);
    ImGui::End();
}

// ---- Win32 / D3D11 ---------------------------------------------------------------------------------------------

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;
Window* g_window = nullptr;

void createTarget() {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

void releaseTarget() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

bool createDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED) // no GPU driver (a server PC, a remote session): the software renderer
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swap, &g_device, &got, &g_context);
    if (FAILED(hr))
        return false;
    createTarget();
    return true;
}

void destroyDevice() {
    releaseTarget();
    if (g_swap)
        g_swap->Release();
    if (g_context)
        g_context->Release();
    if (g_device)
        g_device->Release();
    g_swap = nullptr;
    g_context = nullptr;
    g_device = nullptr;
}

LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam))
        return true;
    switch (msg) {
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                g_resizeW = LOWORD(lParam);
                g_resizeH = HIWORD(lParam);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lParam);
            const float s = g_window ? g_window->scale : 1.0f;
            mm->ptMinTrackSize.x = static_cast<LONG>(900 * s);
            mm->ptMinTrackSize.y = static_cast<LONG>(620 * s);
            return 0;
        }
        case WM_CLOSE:
            if (g_window && g_window->snap.playerCount > 0 && !g_window->closing)
                g_window->askClose = true;
            else if (g_window)
                g_window->closing = true;
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU)
                return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool serverWindowAvailable() {
    return true;
}

int runServerWindow(ServerHost& host) {
    Window w(host);
    g_window = &w;
    if (const char* t = std::getenv("DRAKAN_SERVER_WINDOW_SELFTEST")) {
        const std::string spec = t;
        size_t pos = 0;
        while (pos < spec.size()) {
            const size_t end = std::min(spec.find(';', pos), spec.size());
            const std::string item = spec.substr(pos, end - pos);
            if (item.rfind("kick=", 0) == 0)
                w.testKick = item.substr(5);
            else if (item.rfind("tab=", 0) == 0)
                w.testTab = item.substr(4);
            else if (item.rfind("close=", 0) == 0)
                w.testCloseAfter = std::atof(item.c_str() + 6);
            pos = end + 1;
        }
    }

    std::thread serverThread([&host] { host.run(); });

    ImGui_ImplWin32_EnableDpiAwareness();
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = L"DrakanServerWindow";
    RegisterClassExW(&wc);
    const float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    w.scale = scale > 0 ? scale : 1.0f;
    w.hwnd = CreateWindowW(wc.lpszClassName, L"Drakan Server", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           static_cast<int>(1240 * w.scale), static_cast<int>(820 * w.scale), nullptr, nullptr, inst,
                           nullptr);
    if (!w.hwnd || !createDevice(w.hwnd)) {
        if (w.hwnd)
            DestroyWindow(w.hwnd);
        destroyDevice();
        UnregisterClassW(wc.lpszClassName, inst);
        host.log(LogLine::Error, "the server window cannot open on this PC (no Direct3D 11); run it with --console "
                                 "or --headless");
        host.requestQuit();
        serverThread.join();
        g_window = nullptr;
        return 1;
    }
    w.scale = ImGui_ImplWin32_GetDpiScaleForHwnd(w.hwnd);
    if (w.scale <= 0)
        w.scale = 1.0f;
    ShowWindow(w.hwnd, SW_SHOWDEFAULT);
    UpdateWindow(w.hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    applyStyle(w.scale);
    loadFonts(w.fonts, w.scale);
    ImGui_ImplWin32_Init(w.hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    w.testStart = ImGui::GetTime();

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                done = true;
        }
        if (done)
            break;
        if (w.closing || host.quitRequested()) {
            host.requestQuit();
            break;
        }
        if (IsIconic(w.hwnd)) {
            Sleep(50);
            continue;
        }
        if (g_resizeW != 0 && g_resizeH != 0) {
            releaseTarget();
            g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            createTarget();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        drawFrame(w);
        ImGui::Render();
        const float clear[4] = {kBgDeep.x, kBgDeep.y, kBgDeep.z, 1.0f};
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    // The server thread tells the players and closes; the window goes away first so closing feels immediate.
    ShowWindow(w.hwnd, SW_HIDE);
    host.requestQuit();
    serverThread.join();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroyDevice();
    DestroyWindow(w.hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    g_window = nullptr;
    return 0;
}

} // namespace drakan::server
