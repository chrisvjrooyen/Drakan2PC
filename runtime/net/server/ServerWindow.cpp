// The dedicated server's window: status, players (kick), match controls with map pictures, the next match's game type,
// campaign and level, the map rotation, co-op characters and saves, mod packs, every setting (with file and folder
// pickers), and the server log with a command line. Win32 + Direct3D 11 + Dear ImGui. It never touches the MatchServer:
// each action is a console command line posted to ServerHost (the same commands the text console takes), and what it
// shows comes from ServerHost::snapshot() / logSince(). See docs/reference/netcode.md "Dedicated server".
#include "ServerWindow.h"

#include "ModFolder.h"
#include "ServerHost.h"
#include "ServerSetup.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d11.h>
#include <windows.h>
#include <shobjidl.h>
#include <wincodec.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"

#include "common/Path.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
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

    std::string nextCampaign, nextCampaignBase;
    std::string nextGroup, nextGroupBase;

    // settings
    std::map<std::string, std::string> edit, editBase;
    bool showPassword = false;

    // maps tab, co-op tab
    std::string selectedMap;
    std::string selectedSave;
    char renameTo[64] = {};
    bool openRename = false, openDelete = false;

    // first-time setup page (setup-done = no, --setup, or Settings > Run setup)
    bool setup = false;
    bool setupInit = false;
    bool setupCancel = false; // opened from the Settings tab: Cancel goes back
    SetupChoices setupC;
    GameFolderInfo setupGame;
    DiscInfo setupDisc;
    std::string setupDiscFor, setupPacksFor;
    bool setupPacksRead = false;
    std::vector<net::ServerModPack> setupPacks;
    std::string selectedMapPack;

    // closing
    bool askClose = false;
    bool closing = false;

    // window self test (DRAKAN_SERVER_WINDOW_SELFTEST="kick=<name>;close=<seconds>", also tab=, focus=, map=, shot=,
    // click= and setup): drives the same actions as the buttons, for the dedicated server harness's screenshots.
    std::string testKick, testTab, testFocus;
    double testKickAt = -1.0, testCloseAfter = -1.0, testStart = 0.0;
    std::vector<std::pair<double, std::string>> testShots; // "shot=<seconds>@<file.png>": the window's own picture
    struct TestClick {
        double at;
        float x, y;
        int phase = 0; // 0 waiting, 1 pressed
    };
    std::vector<TestClick> testClicks; // "click=<seconds>@<x>,<y>": a left click at that pixel

    explicit Window(ServerHost& h) : host(h) {}

    void post(const std::string& line, bool echo = true) {
        if (echo)
            host.log(LogLine::Echo, "> " + commandForLog(line));
        host.post(line);
    }
};

// ---- map pictures ----------------------------------------------------------------------------------------------
// The arena map pictures (scripts/buildtool/kit/art/maps/*.png) are resources of DrakanServer.exe (MapPictures.rc,
// generated by CMake), named after the file: "Hill of Fire (ground)" -> HILL_OF_FIRE__GROUND_. Decoded with the
// Windows Imaging Component on first use, scaled down and kept as Direct3D textures.

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;

struct Picture {
    ID3D11ShaderResourceView* view = nullptr;
    int width = 0, height = 0;
};

std::string pictureKey(const std::string& mapName) {
    std::string k;
    for (unsigned char c : mapName)
        k += std::isalnum(c) ? static_cast<char>(std::toupper(c)) : '_';
    return k;
}

bool hasPictureResource(const std::string& key) {
    return FindResourceA(GetModuleHandleW(nullptr), key.c_str(), MAKEINTRESOURCEA(10)) != nullptr; // RT_RCDATA
}

Picture decodePicture(const std::string& key) {
    Picture pic;
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceA(mod, key.c_str(), MAKEINTRESOURCEA(10));
    HGLOBAL mem = res ? LoadResource(mod, res) : nullptr;
    const void* bytes = mem ? LockResource(mem) : nullptr;
    const DWORD size = res ? SizeofResource(mod, res) : 0;
    if (!bytes || size == 0 || !g_device)
        return pic;
    IWICImagingFactory* wic = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* convert = nullptr;
    UINT w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(bytes)), size)) &&
        SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0) {
        // At most 640 wide: the window never shows them bigger, and 13 full size pictures would waste memory.
        const UINT tw = std::min<UINT>(w, 640), th = std::max<UINT>(1, h * tw / w);
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)) &&
            SUCCEEDED(wic->CreateFormatConverter(&convert)) &&
            SUCCEEDED(convert->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                          WICBitmapPaletteTypeCustom))) {
            rgba.resize(static_cast<size_t>(tw) * th * 4);
            if (SUCCEEDED(convert->CopyPixels(nullptr, tw * 4, static_cast<UINT>(rgba.size()), rgba.data()))) {
                D3D11_TEXTURE2D_DESC td = {};
                td.Width = tw;
                td.Height = th;
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_IMMUTABLE;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA init = {rgba.data(), tw * 4, 0};
                ID3D11Texture2D* tex = nullptr;
                if (SUCCEEDED(g_device->CreateTexture2D(&td, &init, &tex)) && tex) {
                    if (SUCCEEDED(g_device->CreateShaderResourceView(tex, nullptr, &pic.view))) {
                        pic.width = static_cast<int>(tw);
                        pic.height = static_cast<int>(th);
                    }
                    tex->Release();
                }
            }
        }
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{convert, scaler, frame, decoder, stream, wic})
        if (u)
            u->Release();
    return pic;
}

std::map<std::string, Picture> g_pictures; // by key; a failed decode stays as an empty entry

const Picture* mapPicture(const std::string& mapName) {
    if (mapName.empty())
        return nullptr;
    const std::string key = pictureKey(mapName);
    auto it = g_pictures.find(key);
    if (it == g_pictures.end())
        it = g_pictures.emplace(key, hasPictureResource(key) ? decodePicture(key) : Picture{}).first;
    return it->second.view ? &it->second : nullptr;
}

void releasePictures() {
    for (auto& [key, pic] : g_pictures)
        if (pic.view)
            pic.view->Release();
    g_pictures.clear();
}

// ---- file and folder pickers -----------------------------------------------------------------------------------
// The Windows file dialogs run on a thread of their own (with COM), so the window keeps drawing; the chosen path
// comes back to the window thread, which posts the matching command line. Only one picker at a time.

struct Picker {
    enum class Kind { OpenFile, OpenFiles, SaveFile, Folder };
    std::mutex lock;
    std::atomic<bool> busy{false};
    bool done = false;
    std::vector<std::string> paths; // UTF-8, empty when cancelled
    std::string command;            // what to post: "<command> <path>"; "{}" in it is replaced by the path
    std::thread thread;
} g_picker;

std::string utf8FromWide(const wchar_t* w) {
    if (!w)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? static_cast<size_t>(n - 1) : 0, '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring wideFromUtf8(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(n > 0 ? static_cast<size_t>(n - 1) : 0, L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
    return out;
}

// A path inside the server's working folder is kept relative ("logs/server.log"), so the folder can move.
std::string tidyPath(const std::string& path, const std::string& workDir) {
    namespace fs = std::filesystem;
    if (workDir.empty())
        return path;
    std::error_code ec;
    const fs::path rel = fs::relative(common::pathFromUtf8(path), common::pathFromUtf8(workDir), ec);
    std::string out = common::utf8FromPath(rel);
    if (ec || out.empty() || rel.is_absolute() || out.rfind("..", 0) == 0)
        return path;
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

void runPicker(HWND owner, Picker::Kind kind, std::wstring title, std::vector<COMDLG_FILTERSPEC> filters,
               std::wstring defaultExt, std::wstring startIn) {
    std::vector<std::string> chosen;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        const bool save = kind == Picker::Kind::SaveFile;
        IFileDialog* dlg = nullptr;
        HRESULT hr = save ? CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(reinterpret_cast<IFileSaveDialog**>(&dlg)))
                          : CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(reinterpret_cast<IFileOpenDialog**>(&dlg)));
        if (SUCCEEDED(hr) && dlg) {
            FILEOPENDIALOGOPTIONS opts = 0;
            dlg->GetOptions(&opts);
            opts |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
            if (kind == Picker::Kind::Folder)
                opts |= FOS_PICKFOLDERS;
            if (kind == Picker::Kind::OpenFiles)
                opts |= FOS_ALLOWMULTISELECT;
            if (kind == Picker::Kind::OpenFile || kind == Picker::Kind::OpenFiles)
                opts |= FOS_FILEMUSTEXIST;
            dlg->SetOptions(opts);
            dlg->SetTitle(title.c_str());
            if (!filters.empty())
                dlg->SetFileTypes(static_cast<UINT>(filters.size()), filters.data());
            if (!defaultExt.empty())
                dlg->SetDefaultExtension(defaultExt.c_str());
            IShellItem* folder = nullptr;
            if (!startIn.empty() &&
                SUCCEEDED(SHCreateItemFromParsingName(startIn.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
                dlg->SetFolder(folder);
                folder->Release();
            }
            if (SUCCEEDED(dlg->Show(owner))) {
                const auto take = [&chosen](IShellItem* item) {
                    PWSTR name = nullptr;
                    if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name) {
                        chosen.push_back(utf8FromWide(name));
                        CoTaskMemFree(name);
                    }
                };
                if (kind == Picker::Kind::OpenFiles) {
                    IShellItemArray* items = nullptr;
                    if (SUCCEEDED(static_cast<IFileOpenDialog*>(dlg)->GetResults(&items)) && items) {
                        DWORD n = 0;
                        items->GetCount(&n);
                        for (DWORD i = 0; i < n; ++i) {
                            IShellItem* item = nullptr;
                            if (SUCCEEDED(items->GetItemAt(i, &item))) {
                                take(item);
                                item->Release();
                            }
                        }
                        items->Release();
                    }
                } else {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(dlg->GetResult(&item))) {
                        take(item);
                        item->Release();
                    }
                }
            }
            dlg->Release();
        }
        CoUninitialize();
    }
    std::lock_guard<std::mutex> g(g_picker.lock);
    g_picker.paths = std::move(chosen);
    g_picker.done = true;
}

// Opens a picker; `command` gets the chosen path (or paths, comma separated) in place of "{}".
void browse(Window& w, Picker::Kind kind, const std::string& command, const wchar_t* title,
            std::vector<COMDLG_FILTERSPEC> filters = {}, const wchar_t* defaultExt = L"", std::string startIn = {}) {
    if (g_picker.busy.exchange(true))
        return;
    if (g_picker.thread.joinable())
        g_picker.thread.join();
    {
        std::lock_guard<std::mutex> g(g_picker.lock);
        g_picker.done = false;
        g_picker.paths.clear();
        g_picker.command = command;
    }
    if (startIn.empty())
        startIn = w.snap.workDir;
    else if (!common::pathFromUtf8(startIn).is_absolute())
        startIn = common::utf8FromPath(common::pathFromUtf8(w.snap.workDir) / common::pathFromUtf8(startIn));
    std::error_code ec;
    if (!std::filesystem::is_directory(common::pathFromUtf8(startIn), ec))
        startIn = w.snap.workDir;
    std::replace(startIn.begin(), startIn.end(), '/', '\\');
    g_picker.thread = std::thread(runPicker, w.hwnd, kind, std::wstring(title), std::move(filters),
                                  std::wstring(defaultExt), wideFromUtf8(startIn));
}

std::string quoteArg(const std::string& s);
void setupPicked(Window& w, const std::string& field, const std::vector<std::string>& paths);

// Called every frame: posts the command of a finished picker.
void collectPicker(Window& w) {
    if (!g_picker.busy)
        return;
    std::vector<std::string> paths;
    std::string command;
    {
        std::lock_guard<std::mutex> g(g_picker.lock);
        if (!g_picker.done)
            return;
        paths = g_picker.paths;
        command = g_picker.command;
    }
    g_picker.thread.join();
    g_picker.busy = false;
    if (paths.empty())
        return;
    std::string list;
    for (const std::string& p : paths)
        list += (list.empty() ? "" : ", ") + tidyPath(p, w.snap.workDir);
    if (!command.empty() && command[0] == '@') { // a setup page field, not a console command
        std::vector<std::string> tidy;
        for (const std::string& p : paths)
            tidy.push_back(tidyPath(p, w.snap.workDir));
        setupPicked(w, command.substr(1), tidy);
        return;
    }
    const size_t at = command.find("{}");
    w.post(at == std::string::npos ? command + " " + quoteArg(list)
                                   : command.substr(0, at) + quoteArg(list) + command.substr(at + 2));
}

std::string quoteArg(const std::string& s) {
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

const HostSnapshot::CampaignChoice* findCampaign(const HostSnapshot& s, const std::string& id) {
    for (const auto& c : s.campaigns)
        if (c.id == id)
            return &c;
    return nullptr;
}

std::vector<std::string> splitCommas(const std::string& text) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t end = std::min(text.find(',', pos), text.size());
        std::string item = text.substr(pos, end - pos);
        while (!item.empty() && item.front() == ' ')
            item.erase(item.begin());
        while (!item.empty() && item.back() == ' ')
            item.pop_back();
        if (!item.empty())
            out.push_back(item);
        pos = end + 1;
    }
    return out;
}

bool sameText(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

bool arenaGroupPicker(const HostSnapshot& s, std::string& group) {
    static const char* const ids[] = {"all", "air", "ground", "master"};
    static const char* const names[] = {"All maps", "Dragon's Duel (air)", "Ground combat", "Dragon Master"};
    const char* label = group.c_str();
    for (int i = 0; i < 4; ++i)
        if (sameText(group, ids[i]))
            label = names[i];
    bool changed = false;
    if (ImGui::BeginCombo("##arenaGroup", label)) {
        for (int i = 0; i < 4; ++i) {
            const bool available =
                !i || std::any_of(s.maps.begin(), s.maps.end(), [i](const auto& map) { return map.rules == ids[i]; });
            ImGui::BeginDisabled(!available);
            if (ImGui::Selectable(names[i], sameText(group, ids[i])) && !sameText(group, ids[i])) {
                group = ids[i];
                changed = true;
            }
            ImGui::EndDisabled();
            if (!available)
                tooltip("Choose a map pack with these arenas under Settings > Map packs.");
        }
        ImGui::EndCombo();
    }
    return changed;
}

// ---- disc profile and mod pack pickers ---------------------------------------------------------------------------

std::string lowerText(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string joinComma(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v)
        out += (out.empty() ? "" : ", ") + s;
    return out;
}

// The required disc profile as a dropdown: any disc, every disc the port knows, or the custom hash already set.
bool discProfileCombo(const char* id, std::string& v) {
    const std::string l = lowerText(v);
    const net::KnownDiscProfile* cur = net::findKnownDiscProfile(v);
    const bool any = l.empty() || l == "any";
    const std::string preview = any   ? std::string("Any disc (every player may join)")
                                : cur ? std::string(cur->label)
                                      : "Custom profile hash " + v;
    bool changed = false;
    if (ImGui::BeginCombo(id, preview.c_str())) {
        if (ImGui::Selectable("Any disc (every player may join)", any)) {
            v.clear();
            changed = true;
        }
        tooltip("Players with a game built from any disc may join.");
        for (const net::KnownDiscProfile& d : net::knownDiscProfiles()) {
            if (ImGui::Selectable(d.label, cur == &d && !any)) {
                v = d.id;
                changed = true;
            }
            tooltip("Only players whose game was built from this disc may join; others are told which disc the "
                    "server needs.");
        }
        if (!any && !cur)
            ImGui::Selectable(preview.c_str(), true);
        ImGui::EndCombo();
    }
    return changed;
}

struct PackItem {
    std::string id, name, description, campaign, error, file;
};

std::vector<PackItem> packItems(const HostSnapshot& s) {
    std::vector<PackItem> out;
    for (const auto& m : s.modPacks)
        out.push_back({m.id, m.name.empty() ? m.id : m.name, m.description, m.campaign, m.error, m.file});
    return out;
}

std::vector<PackItem> packItems(const std::vector<net::ServerModPack>& packs) {
    std::vector<PackItem> out;
    for (const auto& m : packs)
        out.push_back({m.id, m.name.empty() ? m.id : m.name, m.description, m.campaign, m.error, m.file});
    return out;
}

// A dropdown of the mod packs with a tick box each: `chosen` holds their ids (`byName` false) or names.
bool packListCombo(const char* id, std::vector<std::string>& chosen, const std::vector<PackItem>& packs, bool byName,
                   const char* emptyText) {
    const auto has = [&](const std::string& key) {
        return std::any_of(chosen.begin(), chosen.end(), [&](const std::string& c) { return sameText(c, key); });
    };
    std::vector<std::string> shown;
    for (const std::string& c : chosen) {
        std::string label = c;
        for (const PackItem& p : packs)
            if (p.error.empty() && sameText(byName ? p.name : p.id, c))
                label = p.name;
        shown.push_back(label);
    }
    const std::string preview = chosen.empty() ? std::string(emptyText) : joinComma(shown);
    bool changed = false;
    if (ImGui::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLarge)) {
        bool any = false;
        for (const PackItem& p : packs) {
            if (!p.error.empty())
                continue;
            any = true;
            const std::string key = byName ? p.name : p.id;
            bool on = has(key);
            ImGui::PushID(p.file.c_str());
            if (ImGui::Checkbox(p.name.c_str(), &on)) {
                if (on)
                    chosen.push_back(key);
                else
                    chosen.erase(std::remove_if(chosen.begin(), chosen.end(),
                                                [&](const std::string& c) { return sameText(c, key); }),
                                 chosen.end());
                changed = true;
            }
            std::string tip = "id: " + p.id;
            if (!p.campaign.empty())
                tip += "\nco-op campaign: " + p.campaign;
            if (!p.description.empty())
                tip += "\n\n" + p.description;
            tooltip(tip.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kMuted, "%s", p.id.c_str());
            ImGui::PopID();
        }
        // Entries that name no pack of the folder (typed by hand, or a pack since removed) can still be cleared.
        for (size_t i = 0; i < chosen.size(); ++i) {
            const bool known = std::any_of(packs.begin(), packs.end(), [&](const PackItem& p) {
                return p.error.empty() && sameText(byName ? p.name : p.id, chosen[i]);
            });
            if (known)
                continue;
            bool on = true;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Checkbox(chosen[i].c_str(), &on) && !on) {
                chosen.erase(chosen.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::SameLine();
            ImGui::TextColored(kAmber, "not in the mods folder");
            ImGui::PopID();
        }
        if (!any && chosen.empty())
            ImGui::TextColored(kMuted, "No mod packs in the mods folder.");
        ImGui::EndCombo();
    }
    return changed;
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

// "Level 1A - Surdana" -> "1A", "Surdana"; other titles keep the whole name as the place.
void splitLevelTitle(const std::string& title, std::string& code, std::string& place) {
    code.clear();
    place = title;
    if (title.rfind("Level ", 0) == 0) {
        const size_t dash = title.find(" - ");
        code = title.substr(6, dash == std::string::npos ? std::string::npos : dash - 6);
        place = dash == std::string::npos ? std::string() : title.substr(dash + 3);
    }
}

void centeredText(ImDrawList* dl, ImFont* font, float x0, float x1, float y, ImU32 col, const std::string& text) {
    const float size = font->FontSize;
    const ImVec2 ts = font->CalcTextSizeA(size, x1 - x0, 0.0f, text.c_str());
    dl->AddText(font, size, ImVec2(x0 + std::max(0.0f, (x1 - x0 - ts.x) * 0.5f), y), col, text.c_str());
}

// A map's picture, 16:9, `width` wide, with its name over the bottom. Maps without a picture and campaign levels
// (their pictures come from the game disc, which the server does not have) get a drawn card: the level's code and
// name. `kicker` is a small line above the name ("Next match", "Co-op campaign").
void mapCard(Window& w, const std::string& title, const std::string& kicker, float width, bool campaign,
             const std::string& footer = {}) {
    const float h = std::floor(width * 9.0f / 16.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + width, p0.y + h);
    const float r = 5 * w.scale, pad = 12 * w.scale;
    const Picture* pic = campaign ? nullptr : mapPicture(title);
    if (pic) {
        // Cover the 16:9 frame (the pictures are 16:9 already; crop if not).
        const float aspect = static_cast<float>(pic->width) / static_cast<float>(pic->height);
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (aspect > 16.0f / 9.0f) {
            const float keep = (16.0f / 9.0f) / aspect;
            uv0.x = (1 - keep) * 0.5f;
            uv1.x = 1 - uv0.x;
        }
        dl->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(pic->view)), p0, p1, uv0, uv1,
                            IM_COL32_WHITE, r);
        const float footH = footer.empty() ? 0.0f : w.fonts.body->FontSize + 2 * w.scale;
        const float band = ImGui::GetFontSize() * 3.2f + footH;
        dl->AddRectFilledMultiColor(ImVec2(p0.x, p1.y - band), p1, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
                                    IM_COL32(8, 6, 4, 230), IM_COL32(8, 6, 4, 230));
        float y = p1.y - pad - footH - w.fonts.big->FontSize;
        dl->AddText(w.fonts.big, w.fonts.big->FontSize, ImVec2(p0.x + pad, y), ImGui::GetColorU32(kCream),
                    title.c_str());
        if (!kicker.empty())
            dl->AddText(w.fonts.bold, w.fonts.bold->FontSize, ImVec2(p0.x + pad, y - w.fonts.bold->FontSize - 2),
                        ImGui::GetColorU32(kGold), kicker.c_str());
        if (!footer.empty())
            dl->AddText(w.fonts.body, w.fonts.body->FontSize, ImVec2(p0.x + pad, p1.y - pad - w.fonts.body->FontSize),
                        ImGui::GetColorU32(kMuted), footer.c_str());
    } else {
        // Leather card with a brass inner frame.
        dl->AddRectFilledMultiColor(p0, p1, IM_COL32(52, 39, 25, 255), IM_COL32(44, 32, 21, 255),
                                    IM_COL32(18, 14, 10, 255), IM_COL32(22, 17, 12, 255));
        const ImU32 brass = ImGui::GetColorU32(ImVec4(kGoldDim.x, kGoldDim.y, kGoldDim.z, 0.55f));
        const float in = 7 * w.scale;
        dl->AddRect(ImVec2(p0.x + in, p0.y + in), ImVec2(p1.x - in, p1.y - in), brass, r, 0, std::max(1.0f, w.scale));
        // corner diamonds
        const float d = 4 * w.scale;
        for (const ImVec2 c : {ImVec2(p0.x + in, p0.y + in), ImVec2(p1.x - in, p0.y + in), ImVec2(p0.x + in, p1.y - in),
                               ImVec2(p1.x - in, p1.y - in)})
            dl->AddQuadFilled(ImVec2(c.x, c.y - d), ImVec2(c.x + d, c.y), ImVec2(c.x, c.y + d), ImVec2(c.x - d, c.y),
                              ImGui::GetColorU32(kGoldDim));
        std::string code, place;
        if (campaign)
            splitLevelTitle(title, code, place);
        else
            place = title;
        if (place.empty())
            place = title;
        const float lineH = w.fonts.big->FontSize;
        float total = lineH + (code.empty() ? 0 : w.fonts.title->FontSize + 4 * w.scale) +
                      (kicker.empty() ? 0 : w.fonts.bold->FontSize + 6 * w.scale);
        float y = p0.y + (h - total) * 0.5f;
        if (!kicker.empty()) {
            centeredText(dl, w.fonts.bold, p0.x, p1.x, y, ImGui::GetColorU32(kGoldDim), kicker);
            y += w.fonts.bold->FontSize + 6 * w.scale;
        }
        if (!code.empty()) {
            centeredText(dl, w.fonts.title, p0.x, p1.x, y, ImGui::GetColorU32(kGold), code);
            y += w.fonts.title->FontSize + 4 * w.scale;
        }
        centeredText(dl, w.fonts.big, p0.x + pad, p1.x - pad, y, ImGui::GetColorU32(kCream), place);
        if (!footer.empty())
            centeredText(dl, w.fonts.body, p0.x + pad, p1.x - pad, p1.y - in - pad - w.fonts.body->FontSize,
                         ImGui::GetColorU32(kMuted), footer);
    }
    dl->AddRect(p0, p1, ImGui::GetColorU32(ImVec4(0.45f, 0.34f, 0.16f, 0.9f)), r, 0, std::max(1.0f, w.scale));
    ImGui::Dummy(ImVec2(width, h));
}

const HostSnapshot::MapChoice* findMap(const HostSnapshot& s, const std::string& name) {
    for (const auto& m : s.maps)
        if (sameText(m.name, name) || sameText(m.id, name))
            return &m;
    return nullptr;
}

std::string mapFooter(const HostSnapshot::MapChoice& m) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "%u players  |  %u spawns  |  %u pickups%s%s", m.maxPlayers, m.spawns, m.pickups,
                  m.rules.empty() ? "" : "  |  ", m.rules.c_str());
    return buf;
}

// The level or map a `mode` / `level` pair resolves to ("" = the first that fits, as the server picks it).
std::string resolveLevel(const HostSnapshot& s, const std::string& mode, const std::string& level,
                         const std::string& campaign, const std::string& group) {
    if (!level.empty())
        return level;
    if (mode == "coop") {
        if (const auto* c = findCampaign(s, campaign))
            return !c->start.empty() ? c->start : (c->levels.empty() ? std::string() : c->levels.front());
        return {};
    }
    const auto fits = s.levelOptions(mode, campaign, group, settingValue(s, "teams"), s.rotation);
    return fits.empty() ? std::string() : fits.front();
}

// The width of the cards beside the text of the Match tab.
float cardWidth(Window& w) {
    // Leave room for the three selectors and the Apply row at the initial window size.
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float controls = ImGui::GetFrameHeightWithSpacing() * 3 + 65 * w.scale;
    const float byHeight = std::max(200 * w.scale, (avail.y - controls) * 16 / 9);
    return std::floor(std::min({avail.x * 0.55f, 400 * w.scale, byHeight}));
}

void cardFor(Window& w, const std::string& mode, const std::string& level, const std::string& kicker, float width,
             const std::string& campaign) {
    const bool coop = mode == "coop" || mode == "co-op";
    const HostSnapshot::MapChoice* m = coop ? nullptr : findMap(w.snap, level);
    const auto* c = coop ? findCampaign(w.snap, campaign) : nullptr;
    mapCard(w, m ? m->name : (level.empty() ? std::string("No level chosen") : level), kicker, width, coop,
            m   ? mapFooter(*m)
            : c ? c->name
                : std::string());
}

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
        cardFor(w, s.modeText, s.level, coop ? "Co-op campaign" : "", cardWidth(w), s.campaign);
        ImGui::SameLine(0, 14 * w.scale);
        ImGui::BeginGroup();
        ImGui::PushFont(w.fonts.big);
        std::string phase = s.phase;
        phase[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(phase[0])));
        ImGui::TextColored(kCream, "%s", phase.c_str());
        ImGui::PopFont();
        if (!s.countdown.empty())
            ImGui::TextColored(kAmber, "%s", s.countdown.c_str());
        std::string type = s.modeText;
        if (!type.empty())
            type[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(type[0])));
        ImGui::TextColored(kMuted, "Game type");
        if (!s.modeId.empty())
            type += " (" + s.modeId + ")";
        if (s.teamCount > 0)
            type += ", " + std::to_string(s.teamCount) + " teams";
        ImGui::TextWrapped("%s", type.c_str());
        ImGui::TextColored(kMuted, "Players");
        ImGui::Text("%zu of %u%s", s.playerCount, s.maxPlayers, s.playerCount == 0 && playing ? "  (runs empty)" : "");
        ImGui::EndGroup();
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        const ImVec2 bs(ImGui::GetContentRegionAvail().x * 0.5f - ImGui::GetStyle().ItemSpacing.x * 0.5f, 34 * w.scale);
        if (button("Start match now", lobby,
                   "Start from the lobby now (with the start countdown), without waiting for Ready. With nobody "
                   "connected the match runs empty; players who join later drop straight in.",
                   bs))
            w.post("start");
        ImGui::SameLine();
        if (button("End match", playing, "End the running match; the results screen shows.", bs))
            w.post("end");
        if (button("Restart match", playing || results, "End the match and play the same level or map again.", bs))
            w.post("restart");
        ImGui::SameLine();
        if (button("Next map", !coop && (lobby || results),
                   coop ? "Co-op plays the campaign: choose the level under Next match."
                        : "Move on to the next map of the rotation (Maps tab) that fits the game type.",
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
    const std::string curCampaign = settingValue(s, "campaign");
    if (!w.nextInit || (w.nextMode == w.nextModeBase && w.nextLevel == w.nextLevelBase &&
                        w.nextCampaign == w.nextCampaignBase && w.nextGroup == w.nextGroupBase)) {
        w.nextMode = w.nextModeBase = curMode;
        w.nextLevel = w.nextLevelBase = curLevel;
        w.nextCampaign = w.nextCampaignBase = curCampaign;
        w.nextGroup = w.nextGroupBase = settingValue(s, "arena-group");
        w.nextInit = true;
    }
    {
        const bool c = w.nextMode == "coop";
        cardFor(w, w.nextMode, resolveLevel(s, w.nextMode, w.nextLevel, w.nextCampaign, w.nextGroup),
                c ? "Co-op campaign" : "", cardWidth(w), w.nextCampaign);
        ImGui::SameLine(0, 14 * w.scale);
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, "%s",
                           !on     ? "Used when the server starts."
                           : lobby ? "Changes apply to the lobby immediately."
                                   : "Changes apply at the next match.");
        if (c && !w.snap.launchSave.empty() && w.nextMode == w.nextModeBase)
            ImGui::TextColored(kGold, "Starts from the save \"%s\" (Co-op tab).", w.snap.launchSave.c_str());
        else
            ImGui::TextColored(kMuted, c ? "Choose a save in Co-op. Set player slots in Settings."
                                         : "Set teams and limits in Settings. Choose the rotation in Maps.");
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::Dummy(ImVec2(0, 2 * w.scale));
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
    const bool nextCoop = w.nextMode == "coop";
    if (nextCoop) {
        const auto* camp = findCampaign(s, w.nextCampaign);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Campaign");
        ImGui::SameLine(130 * w.scale);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##campaign", camp ? camp->name.c_str() : w.nextCampaign.c_str())) {
            for (const auto& c : s.campaigns) {
                if (ImGui::Selectable(c.name.c_str(), c.id == w.nextCampaign)) {
                    if (c.id != w.nextCampaign)
                        w.nextLevel.clear();
                    w.nextCampaign = c.id;
                }
                if (!c.description.empty())
                    tooltip(c.description.c_str());
            }
            ImGui::EndCombo();
        }
    }
    if (!nextCoop) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Arena group");
        ImGui::SameLine(130 * w.scale);
        ImGui::SetNextItemWidth(-1);
        if (arenaGroupPicker(s, w.nextGroup))
            w.nextLevel.clear();
    }
    const auto levels = s.levelOptions(w.nextMode, w.nextCampaign, w.nextGroup, settingValue(s, "teams"), s.rotation);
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
    const bool changed = w.nextMode != w.nextModeBase || w.nextLevel != w.nextLevelBase ||
                         (nextCoop ? w.nextCampaign != w.nextCampaignBase : w.nextGroup != w.nextGroupBase);
    if (button("Apply", changed && (nextCoop || !levels.empty()), nullptr, ImVec2(120 * w.scale, 32 * w.scale))) {
        const bool custom = !nextCoop && w.nextMode != "dm" && w.nextMode != "tdm";
        w.host.postSettings({{"mode", custom ? "dm" : w.nextMode},
                             {"game-mode", custom ? w.nextMode : ""},
                             {"level", w.nextLevel},
                             {nextCoop ? "campaign" : "arena-group", nextCoop ? w.nextCampaign : w.nextGroup}});
        w.nextInit = false; // follow the settings again once the host took it
    }
    ImGui::SameLine();
    if (button("Undo", changed, nullptr, ImVec2(120 * w.scale, 32 * w.scale)))
        w.nextInit = false;
    ImGui::EndChild();
}

void drawMaps(Window& w) {
    const HostSnapshot& s = w.snap;
    const float left = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.58f;
    ImGui::BeginChild("rotation", ImVec2(left, 0), ImGuiChildFlags_Borders);
    heading(w, "Map rotation");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "%s",
                       s.rotation.empty()
                           ? "No rotation: every map that fits the game type is played in turn. Tick maps to make a "
                             "rotation; then Next map, the map vote and nextmap only use the ticked maps, in order."
                           : "Next map, the map vote and nextmap only use the ticked maps, in this order. The "
                             "change applies at once.");
    ImGui::PopTextWrapPos();
    if (button("Clear rotation", !s.rotation.empty(), "Untick every map: every map that fits plays again."))
        w.post("rotation clear");
    // Rotation maps first, in order, then the others.
    std::vector<const HostSnapshot::MapChoice*> order;
    for (const std::string& r : s.rotation)
        if (const auto* m = findMap(s, r))
            order.push_back(m);
    for (const auto& m : s.maps)
        if (std::find(order.begin(), order.end(), &m) == order.end())
            order.push_back(&m);
    if (w.selectedMap.empty() && !order.empty())
        w.selectedMap = order.front()->name;
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersOuter |
                                  ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("maps", 6, flags, ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Play", ImGuiTableColumnFlags_WidthFixed, 44 * w.scale);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 26 * w.scale);
        ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 3.2f);
        ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("Rules", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Order", ImGuiTableColumnFlags_WidthFixed, 66 * w.scale);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < order.size(); ++i) {
            const auto& m = *order[i];
            const bool in = i < s.rotation.size();
            ImGui::PushID(m.id.c_str());
            ImGui::TableNextRow(0, 28 * w.scale);
            ImGui::TableNextColumn();
            bool tick = in;
            if (ImGui::Checkbox("##in", &tick))
                w.post(std::string(tick ? "rotation add " : "rotation remove ") + quoteArg(m.name));
            tooltip(in ? "In the rotation: untick to leave it out." : "Tick to add it at the end of the rotation.");
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (in)
                ImGui::TextColored(kGoldDim, "%zu", i + 1);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (ImGui::Selectable(m.name.c_str(), w.selectedMap == m.name,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
                w.selectedMap = m.name;
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%u", m.maxPlayers);
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%s", m.rules.empty() ? "standard" : m.rules.c_str());
            ImGui::TableNextColumn();
            if (in) {
                if (button("^", i > 0, "Earlier in the rotation", ImVec2(28 * w.scale, 0)))
                    w.post("rotation move " + quoteArg(m.name) + " " + std::to_string(i));
                ImGui::SameLine(0, 4 * w.scale);
                if (button("v", i + 1 < s.rotation.size(), "Later in the rotation", ImVec2(28 * w.scale, 0)))
                    w.post("rotation move " + quoteArg(m.name) + " " + std::to_string(i + 2));
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("mapinfo", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const HostSnapshot::MapChoice* m = findMap(s, w.selectedMap);
    heading(w, m ? m->name.c_str() : "Map");
    if (m) {
        mapCard(w, m->name, "", ImGui::GetContentRegionAvail().x, false, mapFooter(*m));
        ImGui::Dummy(ImVec2(0, 2 * w.scale));
        if (!m->description.empty()) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(m->description.c_str());
            ImGui::PopTextWrapPos();
        }
        const auto row = [&](const char* k, const std::string& v) {
            ImGui::TextColored(kMuted, "%s", k);
            ImGui::SameLine(120 * w.scale);
            ImGui::TextWrapped("%s", v.c_str());
        };
        row("Map id", m->id);
        if (!m->level.empty())
            row("Level", m->level + (m->game.empty() ? "" : "  (" + m->game + ")"));
        std::string types = m->dm && m->tdm ? "deathmatch, team deathmatch" : m->dm ? "deathmatch" : "team deathmatch";
        for (const std::string& mode : m->modes)
            types += ", " + mode;
        row("Game types", types);
        row("Spawns", std::to_string(m->spawns) + " spawn points, " + std::to_string(m->pickups) + " pickups");
        ImGui::Dummy(ImVec2(0, 4 * w.scale));
        if (button("Play it next", true,
                   "Make it the map of the next match (in the lobby at once, else when this match is over).",
                   ImVec2(150 * w.scale, 30 * w.scale)))
            w.post("level " + quoteArg(m->name));
    }
    ImGui::EndChild();
}

void drawCoop(Window& w) {
    const HostSnapshot& s = w.snap;
    const float avail = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::BeginChild("campaign", ImVec2(std::floor(avail * 0.28f), 0), ImGuiChildFlags_Borders);
    heading(w, "Campaign");
    const std::string chosen = settingValue(s, "campaign");
    const auto* camp = findCampaign(s, chosen);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##camp", camp ? camp->name.c_str() : chosen.c_str())) {
        for (const auto& c : s.campaigns) {
            if (ImGui::Selectable(c.name.c_str(), c.id == chosen) && c.id != chosen) {
                if (settingValue(s, "mode") == "coop")
                    w.host.postSettings({{"campaign", c.id}, {"level", ""}});
                else
                    w.host.postSettings({{"campaign", c.id}});
            }
            if (!c.description.empty())
                tooltip(c.description.c_str());
        }
        ImGui::EndCombo();
    }
    if (camp) {
        mapCard(w, camp->name, camp->id.empty() ? "The disc's campaign" : "Campaign pack " + camp->modId,
                ImGui::GetContentRegionAvail().x, false,
                std::to_string(camp->levels.size()) + " levels, from " + camp->start);
        ImGui::PushTextWrapPos(0);
        if (!camp->description.empty())
            ImGui::TextUnformatted(camp->description.c_str());
        ImGui::TextColored(kMuted, "%s",
                           camp->id.empty() ? "Every player has it."
                                            : "Every player needs this mod pack; it is required while the campaign "
                                              "is chosen. The change applies at the next match.");
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("characters", ImVec2(std::floor(avail * 0.27f), 0), ImGuiChildFlags_Borders);
    heading(w, "Characters players may pick");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "Players choose a stand-in character in the co-op lobby; their game only offers the "
                               "ticked ones. Rynn is always allowed. Applies at once.");
    ImGui::PopTextWrapPos();
    if (button("Allow all", true, nullptr, ImVec2(110 * w.scale, 0)))
        w.post("characters all");
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4 * w.scale, 2 * w.scale));
    if (ImGui::BeginTable("chars", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& c : s.characters) {
            ImGui::TableNextColumn();
            ImGui::PushID(c.id);
            bool on = c.allowed;
            ImGui::BeginDisabled(c.id == 0);
            if (ImGui::Checkbox(c.name.c_str(), &on))
                w.post(std::string(on ? "characters allow " : "characters deny ") + quoteArg(c.name));
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("saves", ImVec2(0, 0), ImGuiChildFlags_Borders);
    heading(w, "Co-op saves on this server");
    const bool keep = settingValue(s, "server-saves") != "no";
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(keep ? kMuted : kAmber, "%s",
                       keep ? "The server keeps co-op saves per campaign. Launch one to start the next co-op match "
                              "from it. This version of the game does not send or load server saves yet: import "
                              "saves here, and a launched save starts the match at its level."
                            : "server-saves is off: the server keeps no new saves (Settings, Co-op saves).");
    ImGui::PopTextWrapPos();
    if (!s.launchSave.empty())
        ImGui::TextColored(kGold, "The next co-op match starts from \"%s\".", s.launchSave.c_str());
    const bool sel = !w.selectedSave.empty() && std::any_of(s.saves.begin(), s.saves.end(), [&](const SaveInfo& v) {
        return v.name == w.selectedSave;
    });
    const ImVec2 bs(std::floor((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 4) / 5), 0);
    if (button("Launch", sel, "The next co-op match starts from this save (its level, the world as saved).", bs))
        w.post("saves launch " + quoteArg(w.selectedSave));
    ImGui::SameLine();
    if (button("Start fresh", !s.launchSave.empty(), "The next co-op match starts from the level again.", bs))
        w.post("saves fresh");
    ImGui::SameLine();
    if (button("Rename", sel, nullptr, bs)) {
        std::snprintf(w.renameTo, sizeof w.renameTo, "%s", w.selectedSave.c_str());
        w.openRename = true;
    }
    ImGui::SameLine();
    if (button("Delete", sel, nullptr, bs))
        w.openDelete = true;
    ImGui::SameLine();
    if (button("Import...", !g_picker.busy, "Copy a .dsave file (from another server, a backup) into this campaign.",
               bs))
        browse(w, Picker::Kind::OpenFile, "saves import {}", L"Import a co-op save",
               {{L"Drakan server saves (*.dsave)", L"*.dsave"}});
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersOuter |
                                  ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    if (s.saves.empty()) {
        ImGui::Dummy(ImVec2(0, 10 * w.scale));
        ImGui::TextColored(kMuted, "No saves for this campaign yet.");
    } else if (ImGui::BeginTable("savelist", 4, flags, ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Save", ImGuiTableColumnFlags_WidthStretch, 2.4f);
        ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableHeadersRow();
        for (const SaveInfo& v : s.saves) {
            ImGui::PushID(v.name.c_str());
            ImGui::TableNextRow(0, 26 * w.scale);
            ImGui::TableNextColumn();
            const bool launch = v.name == s.launchSave;
            if (launch)
                ImGui::PushStyleColor(ImGuiCol_Text, kGold);
            if (ImGui::Selectable(v.name.c_str(), w.selectedSave == v.name, ImGuiSelectableFlags_SpanAllColumns))
                w.selectedSave = v.name;
            if (launch)
                ImGui::PopStyleColor();
            if (!v.label.empty() || !v.date.empty())
                tooltip((v.label + (v.label.empty() ? "" : "\n") + "Saved " + v.date).c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(v.level.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%s", v.players.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%llu KB", static_cast<unsigned long long>((v.bytes + 1023) / 1024));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void drawMods(Window& w) {
    const HostSnapshot& s = w.snap;
    const std::string folder = settingValue(s, "mods-folder");
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kMuted, "Mods folder");
    ImGui::SameLine();
    ImGui::TextColored(kCream, "%s", folder.empty() ? "mods" : folder.c_str());
    ImGui::SameLine();
    if (button("Browse...", !g_picker.busy, "Choose the folder with the mod packs."))
        browse(w, Picker::Kind::Folder, "set mods-folder {}", L"Mods folder", {}, L"", folder);
    ImGui::SameLine();
    if (button("Rescan", true, "Read the mods folder again (after adding or removing packs)."))
        w.post("mods rescan");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "Tick Required for the packs every player must have turned on; a player without one is "
                               "refused with a message naming it. Tick Shown for the packs the server list names, so "
                               "players know what to install (none ticked = the required ones). Folder scans read "
                               "only manifests. Select packs under Settings > Map packs to use their arenas. "
                               "Required changes apply at once to new players.");
    ImGui::PopTextWrapPos();
    const std::vector<std::string> required = splitCommas(settingValue(s, "required-mods"));
    const std::vector<std::string> shownMods = splitCommas(settingValue(s, "mods"));
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersOuter |
                                  ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    if (s.modPacks.empty()) {
        ImGui::Dummy(ImVec2(0, 14 * w.scale));
        ImGui::TextColored(kMuted,
                           "No mod packs in this folder. Put mod pack zip files or folders there, then Rescan.");
        return;
    }
    if (ImGui::BeginTable("mods", 6, flags, ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Required", ImGuiTableColumnFlags_WidthFixed, 80 * w.scale);
        ImGui::TableSetupColumn("Shown", ImGuiTableColumnFlags_WidthFixed, 70 * w.scale);
        ImGui::TableSetupColumn("Mod pack", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("Campaign", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("About", ImGuiTableColumnFlags_WidthStretch, 3.5f);
        ImGui::TableHeadersRow();
        for (const auto& m : s.modPacks) {
            ImGui::PushID(m.file.c_str());
            ImGui::TableNextRow(0, 30 * w.scale);
            ImGui::TableNextColumn();
            const bool named =
                std::any_of(required.begin(), required.end(), [&](const std::string& r) { return sameText(r, m.id); });
            if (m.error.empty()) {
                bool on = m.required;
                const bool automatic = m.required && !named;
                ImGui::BeginDisabled(automatic);
                if (ImGui::Checkbox("##req", &on))
                    w.post(std::string(on ? "mods require " : "mods optional ") + m.id);
                ImGui::EndDisabled();
                if (automatic)
                    tooltip("Required by the chosen campaign or map pack.");
            }
            ImGui::TableNextColumn();
            if (m.error.empty()) {
                const std::string label = m.name.empty() ? m.id : m.name;
                bool shown = std::any_of(shownMods.begin(), shownMods.end(),
                                         [&](const std::string& n) { return sameText(n, label); });
                if (ImGui::Checkbox("##shown", &shown)) {
                    std::vector<std::string> next = shownMods;
                    if (shown)
                        next.push_back(label);
                    else
                        next.erase(std::remove_if(next.begin(), next.end(),
                                                  [&](const std::string& n) { return sameText(n, label); }),
                                   next.end());
                    w.post("set mods " + quoteArg(joinComma(next)));
                }
                tooltip("Name this pack in the server list (the mods setting, at most 96 characters).");
            }
            ImGui::TableNextColumn();
            ImGui::PushFont(w.fonts.bold);
            ImGui::TextUnformatted(m.error.empty() ? m.name.c_str() : m.file.c_str());
            ImGui::PopFont();
            if (m.error.empty())
                ImGui::TextColored(kMuted, "%s", m.id.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%s", m.version == "0" ? "" : m.version.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kGoldDim, "%s", m.campaign.c_str());
            ImGui::TableNextColumn();
            ImGui::PushTextWrapPos(0);
            if (!m.error.empty())
                ImGui::TextColored(kRed, "Cannot be read: %s", m.error.c_str());
            else
                ImGui::TextColored(kCream, "%s", m.description.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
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
        ServerHost::Changes edits;
        for (const std::string& k : changed)
            edits.emplace_back(k, w.edit[k]);
        w.host.postSettings(std::move(edits));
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
    if (button("Save as...", changed.empty() && !g_picker.busy,
               "Write these settings to another file (for example a second set of rules).", ImVec2(110 * w.scale, 0)))
        browse(w, Picker::Kind::SaveFile, "save {}", L"Save the server settings",
               {{L"Server settings (*.ini)", L"*.ini"}}, L"ini");
    ImGui::SameLine();
    if (button("Load from...", !g_picker.busy, "Read the settings from another file and apply them.",
               ImVec2(120 * w.scale, 0)))
        browse(w, Picker::Kind::OpenFile, "load {}", L"Load server settings", {{L"Server settings (*.ini)", L"*.ini"}});
    ImGui::SameLine();
    if (button("Run setup...", !g_picker.busy,
               "The first-time setup again: game folder, disc, mod packs, map packs and the basics. The server keeps "
               "running until you finish it.",
               ImVec2(120 * w.scale, 0))) {
        w.setup = true;
        w.setupInit = false;
        w.setupCancel = true;
    }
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
        if (!w.testFocus.empty() && w.testFocus == info.key) {
            ImGui::SetScrollHereY(0.35f);
            w.testFocus.clear();
        }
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
            case SettingKind::ArenaGroup:
                arenaGroupPicker(s, v);
                break;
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
                    for (const std::string& l : s.levelOptions(mode, w.edit["campaign"], w.edit["arena-group"],
                                                               w.edit["teams"], splitCommas(w.edit["map-rotation"])))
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
            case SettingKind::File:
            case SettingKind::Folder: {
                const float bw = 96 * w.scale;
                ImGui::SetNextItemWidth(fieldW - bw - ImGui::GetStyle().ItemSpacing.x);
                if (ImGui::InputTextWithHint("##v", *info.defaultValue ? info.defaultValue : "(none)", buf, sizeof buf))
                    v = buf;
                ImGui::SameLine();
                const std::string key = info.key;
                const std::string set = "set " + key + " {}";
                if (button("Browse...", !g_picker.busy, nullptr, ImVec2(bw, 0))) {
                    const std::string start = v.empty()
                                                  ? std::string()
                                                  : common::utf8FromPath(common::pathFromUtf8(v).parent_path().empty()
                                                                             ? common::pathFromUtf8(".")
                                                                             : common::pathFromUtf8(v).parent_path());
                    if (info.kind == SettingKind::Folder)
                        browse(w, Picker::Kind::Folder, set, L"Choose a folder", {}, L"", v.empty() ? "" : v);
                    else if (key == "log")
                        browse(w, Picker::Kind::SaveFile, set, L"Server log file",
                               {{L"Log files (*.log; *.txt)", L"*.log;*.txt"}, {L"All files", L"*.*"}}, L"log", start);
                    else if (key == "maps")
                        browse(w, Picker::Kind::OpenFiles, set, L"Map pack files",
                               {{L"Map packs (*.ini, *.zip)", L"*.ini;*.zip"}}, L"", start);
                    else if (key == "iso")
                        browse(w, Picker::Kind::OpenFile, set, L"The game's disc image",
                               {{L"Disc images (*.iso)", L"*.iso"}, {L"All files", L"*.*"}}, L"", start);
                    else
                        browse(w, Picker::Kind::SaveFile, set, L"Command file",
                               {{L"Text files (*.txt)", L"*.txt"}, {L"All files", L"*.*"}}, L"txt", start);
                }
                tooltip(info.kind == SettingKind::Folder ? "Pick the folder; it applies at once."
                                                         : "Pick the file; it applies as the badge says.");
                break;
            }
            case SettingKind::Campaign: {
                const auto* c = findCampaign(s, v);
                if (ImGui::BeginCombo("##v", c ? c->name.c_str() : v.c_str())) {
                    for (const auto& k : s.campaigns) {
                        if (ImGui::Selectable(k.name.c_str(), k.id == v))
                            v = k.id;
                        if (!k.description.empty())
                            tooltip(k.description.c_str());
                    }
                    ImGui::EndCombo();
                }
                break;
            }
            case SettingKind::DiscProfile:
                discProfileCombo("##v", v);
                break;
            case SettingKind::ModList: {
                const bool byName = std::string(info.key) == "mods";
                std::vector<std::string> chosen = splitCommas(v);
                if (packListCombo("##v", chosen, packItems(s), byName,
                                  byName ? "the required packs" : "none (players need no mod pack)"))
                    v = joinComma(chosen);
                break;
            }
            case SettingKind::MapList:
            case SettingKind::CharacterList:
                if (ImGui::InputTextWithHint("##v",
                                             info.kind == SettingKind::MapList ? "every map (the Maps tab edits it)"
                                                                               : "all (the Co-op tab ticks them)",
                                             buf, sizeof buf))
                    v = buf;
                break;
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
                : info.apply == SettingApply::Now   ? "Takes effect at once, also during a match."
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

    if (w.openRename) {
        ImGui::OpenPopup("Rename save");
        w.openRename = false;
    }
    ImGui::SetNextWindowSize(ImVec2(460 * w.scale, 0));
    if (ImGui::BeginPopupModal("Rename save", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(kMuted, "Letters, digits, spaces, - and _ (up to 48).");
        ImGui::SetNextItemWidth(-1);
        const bool enter =
            ImGui::InputText("##to", w.renameTo, sizeof w.renameTo, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        if (ImGui::Button("Rename", ImVec2(140 * w.scale, 0)) || enter) {
            if (w.renameTo[0] && w.selectedSave != w.renameTo) {
                w.post("saves rename " + quoteArg(w.selectedSave) + " " + quoteArg(w.renameTo));
                w.selectedSave = w.renameTo;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(140 * w.scale, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (w.openDelete) {
        ImGui::OpenPopup("Delete save");
        w.openDelete = false;
    }
    ImGui::SetNextWindowSize(ImVec2(460 * w.scale, 0));
    if (ImGui::BeginPopupModal("Delete save", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("Delete the save \"%s\"? This cannot be undone.", w.selectedSave.c_str());
        ImGui::Dummy(ImVec2(0, 6 * w.scale));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.14f, 0.10f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.58f, 0.20f, 0.14f, 1.0f));
        if (ImGui::Button("Delete", ImVec2(140 * w.scale, 0))) {
            w.post("saves delete " + quoteArg(w.selectedSave));
            w.selectedSave.clear();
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

// ---- first-time setup page -------------------------------------------------------------------------------------
// Shown instead of the tabs while setup-done is no (the server has not been started), with --setup, or from Settings >
// Run setup. Finishing posts the answers as `set` lines, then `save` (and `server start`).

void setupPicked(Window& w, const std::string& field, const std::vector<std::string>& paths) {
    if (paths.empty())
        return;
    SetupChoices& c = w.setupC;
    if (field == "game")
        c.gameFolder = paths.front();
    else if (field == "iso")
        c.iso = paths.front();
    else if (field == "mods")
        c.modsFolder = paths.front();
    else if (field == "maps")
        for (const std::string& f : paths)
            if (std::find(c.mapPacks.begin(), c.mapPacks.end(), f) == c.mapPacks.end())
                c.mapPacks.push_back(f);
}

bool inputString(const char* id, std::string& v, const char* hint, float width, ImGuiInputTextFlags flags = 0) {
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s", v.c_str());
    ImGui::SetNextItemWidth(width);
    if (ImGui::InputTextWithHint(id, hint, buf, sizeof buf, flags)) {
        v = buf;
        return true;
    }
    return false;
}

void setupLabel(const char* label, float labelW) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kCream, "%s", label);
    ImGui::SameLine(labelW);
}

void setupStatus(bool ok, const std::string& text) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(ok ? kGreen : kAmber, "%s", text.c_str());
    ImGui::PopTextWrapPos();
}

void initSetup(Window& w) {
    ServerSettings current;
    std::string error;
    for (const auto& [key, value] : w.snap.settings)
        current.set(key, value, error);
    w.setupC = setupDefaults(current);
    w.setupGame = w.setupC.gameFolder.empty() ? GameFolderInfo{} : scanGameFolder(w.setupC.gameFolder);
    w.setupDisc = w.setupC.iso.empty() ? DiscInfo{} : detectDisc(w.setupC.iso);
    w.setupDiscFor = w.setupC.iso;
    w.setupPacksRead = false;
    w.setupInit = true;
}

void drawSetup(Window& w) {
    if (!w.setupInit) {
        if (w.snap.settings.empty())
            return; // the first snapshot is not there yet
        initSetup(w);
    }
    SetupChoices& c = w.setupC;
    const float pad = 14 * w.scale;

    ImGui::BeginChild("setupHeader", ImVec2(0, 84 * w.scale), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(pad, 8 * w.scale));
    ImGui::BeginGroup();
    ImGui::PushFont(w.fonts.title);
    ImGui::TextColored(kGold, "Drakan Server");
    ImGui::PopFont();
    ImGui::TextColored(kMuted, w.setupCancel ? "Setup" : "First-time setup");
    ImGui::EndGroup();
    ImGui::SameLine(0, 36 * w.scale);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
    ImGui::PushFont(w.fonts.big);
    ImGui::TextColored(kCream, "%s", w.snap.listening ? "The server is running" : "The server has not started");
    ImGui::PopFont();
    ImGui::TextColored(kMuted, "%s",
                       w.snap.listening
                           ? "Finish applies the answers; a new port needs a restart."
                           : "Choose where the game and its packs are; the server starts when you finish.");
    ImGui::EndGroup();
    ImGui::EndChild();

    const float footerH = ImGui::GetFrameHeightWithSpacing() + 14 * w.scale;
    ImGui::BeginChild("setupBody", ImVec2(0, -footerH), ImGuiChildFlags_Borders);
    const float labelW = 230 * w.scale;
    const float browseW = 100 * w.scale;
    const float fieldW = std::min(
        ImGui::GetContentRegionAvail().x - labelW - browseW - 2 * ImGui::GetStyle().ItemSpacing.x - pad, 640 * w.scale);
    const auto browseButton = [&](const char* id, Picker::Kind kind, const char* field, const wchar_t* title,
                                  std::vector<COMDLG_FILTERSPEC> filters, const std::string& startIn) {
        ImGui::SameLine();
        ImGui::PushID(id);
        if (button("Browse...", !g_picker.busy, nullptr, ImVec2(browseW, 0)))
            browse(w, kind, std::string("@") + field, title, std::move(filters), L"", startIn);
        ImGui::PopID();
    };
    const auto folderOf = [](const std::string& path) {
        return path.empty() ? std::string() : common::utf8FromPath(common::pathFromUtf8(path).parent_path());
    };

    // 1. Game folder
    heading(w, "1   The game");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted,
                       "The Drakan PC folder you start the game from (the one with drakan.exe). The server takes "
                       "the disc image, the mods folder and your own map pack from it. It never runs or reads "
                       "the game itself. Optional: skip it and choose each one below.");
    ImGui::PopTextWrapPos();
    setupLabel("Game folder", labelW);
    const std::string gameBefore = c.gameFolder;
    inputString("##game", c.gameFolder, "(none)", fieldW);
    browseButton("game", Picker::Kind::Folder, "game", L"The Drakan PC game folder", {}, c.gameFolder);
    if (c.gameFolder != gameBefore) {
        w.setupGame = c.gameFolder.empty() ? GameFolderInfo{} : scanGameFolder(c.gameFolder);
        applyGameFolder(c, w.setupGame, true);
    }
    if (!c.gameFolder.empty()) {
        ImGui::SetCursorPosX(labelW);
        if (w.setupGame.found)
            setupStatus(true, "Found: disc image " + (w.setupGame.iso.empty() ? "(none)" : w.setupGame.iso) +
                                  ";  mods folder " +
                                  (w.setupGame.modsFolder.empty() ? "(none)" : w.setupGame.modsFolder) +
                                  ";  map pack " + (w.setupGame.mapPack.empty() ? "(none)" : w.setupGame.mapPack));
        else
            setupStatus(false, w.setupGame.error);
    }
    ImGui::Dummy(ImVec2(0, 8 * w.scale));

    // 2. Disc
    heading(w, "2   The disc");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "The game's disc image. Only its SYSTEM.CNF is read, to tell which disc it is. Players "
                               "whose game was built from another disc can be refused.");
    ImGui::PopTextWrapPos();
    setupLabel("Disc image", labelW);
    inputString("##iso", c.iso, "(none)", fieldW);
    browseButton("iso", Picker::Kind::OpenFile, "iso", L"The game's disc image",
                 {{L"Disc images (*.iso)", L"*.iso"}, {L"All files", L"*.*"}}, folderOf(c.iso));
    if (c.iso != w.setupDiscFor) {
        w.setupDiscFor = c.iso;
        w.setupDisc = c.iso.empty() ? DiscInfo{} : detectDisc(c.iso);
        if (w.setupDisc.profile)
            c.profile = w.setupDisc.profile->id;
    }
    if (!c.iso.empty()) {
        ImGui::SetCursorPosX(labelW);
        if (w.setupDisc.profile)
            setupStatus(true, std::string("This is the ") + w.setupDisc.profile->label + " disc.");
        else
            setupStatus(false, w.setupDisc.error);
    }
    setupLabel("Required disc profile", labelW);
    ImGui::SetNextItemWidth(fieldW);
    discProfileCombo("##profile", c.profile);
    ImGui::Dummy(ImVec2(0, 8 * w.scale));

    // 3. Mod packs
    heading(w, "3   Mod packs");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted,
                       "This folder scan reads only each pack's description (its manifest). Required packs must be "
                       "turned on by every player; the shown ones are named in the server list.");
    ImGui::PopTextWrapPos();
    setupLabel("Mods folder", labelW);
    inputString("##mods", c.modsFolder, "mods", fieldW);
    browseButton("mods", Picker::Kind::Folder, "mods", L"The mods folder", {}, c.modsFolder);
    ImGui::SameLine();
    if (button("Rescan", true, "Read the mods folder again (after adding or removing packs)."))
        w.setupPacksRead = false;
    const std::string modsFolder = c.modsFolder.empty() ? "mods" : c.modsFolder;
    if (!w.setupPacksRead || w.setupPacksFor != modsFolder) {
        w.setupPacks = scanModFolder(modsFolder);
        w.setupPacksFor = modsFolder;
        w.setupPacksRead = true;
    }
    const std::vector<PackItem> packs = packItems(w.setupPacks);
    size_t readable = 0;
    for (const PackItem& p : packs)
        readable += p.error.empty() ? 1 : 0;
    ImGui::SetCursorPosX(labelW);
    if (readable == 0)
        setupStatus(false, "No mod packs in this folder.");
    else
        ImGui::TextColored(kMuted, "%zu mod pack(s) in this folder.", readable);
    setupLabel("Required mod packs", labelW);
    ImGui::SetNextItemWidth(fieldW);
    packListCombo("##required", c.requiredMods, packs, false, "none (players need no mod pack)");
    setupLabel("Mod packs shown", labelW);
    ImGui::SetNextItemWidth(fieldW);
    packListCombo("##shown", c.shownMods, packs, true, "the required packs");
    if (!w.setupGame.enabledMods.empty()) {
        ImGui::SetCursorPosX(labelW);
        ImGui::TextColored(kMuted, "Turned on in your game: %s", joinComma(w.setupGame.enabledMods).c_str());
    }
    ImGui::Dummy(ImVec2(0, 8 * w.scale));

    // 4. Map packs
    heading(w, "4   Map packs");
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted,
                       "Add mp_maps.ini files or ZIP packs with maps/*.ini. Versus players need each selected pack.");
    ImGui::PopTextWrapPos();
    setupLabel("Map pack files", labelW);
    ImGui::BeginGroup();
    if (ImGui::BeginListBox("##maps", ImVec2(fieldW, 4.5f * ImGui::GetTextLineHeightWithSpacing()))) {
        if (c.mapPacks.empty())
            ImGui::TextColored(kMuted, "None: only the built-in maps.");
        for (const std::string& f : c.mapPacks)
            if (ImGui::Selectable(f.c_str(), f == w.selectedMapPack))
                w.selectedMapPack = f;
        ImGui::EndListBox();
    }
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (button("Add...", !g_picker.busy, "Add map pack files.", ImVec2(browseW, 0)))
        browse(w, Picker::Kind::OpenFiles, "@maps", L"Map pack files", {{L"Map packs (*.ini, *.zip)", L"*.ini;*.zip"}},
               L"", c.gameFolder);
    const bool picked = std::find(c.mapPacks.begin(), c.mapPacks.end(), w.selectedMapPack) != c.mapPacks.end();
    if (button("Remove", picked, "Remove the selected file from the list.", ImVec2(browseW, 0))) {
        c.mapPacks.erase(std::remove(c.mapPacks.begin(), c.mapPacks.end(), w.selectedMapPack), c.mapPacks.end());
        w.selectedMapPack.clear();
    }
    ImGui::EndGroup();
    ImGui::Dummy(ImVec2(0, 8 * w.scale));

    // 5. The server
    heading(w, "5   The server");
    setupLabel("Server name", labelW);
    inputString("##name", c.name, "Drakan Server", fieldW);
    setupLabel("UDP port", labelW);
    inputString("##port", c.port, "47800", fieldW, ImGuiInputTextFlags_CharsDecimal);
    setupLabel("Game type", labelW);
    {
        static const char* const kIds[] = {"coop", "dm", "tdm"};
        static const char* const kNames[] = {"Co-op campaign", "Deathmatch", "Team deathmatch"};
        const char* cur = c.mode.empty() ? kNames[1] : c.mode.c_str();
        for (int i = 0; i < 3; ++i)
            if (c.mode == kIds[i])
                cur = kNames[i];
        ImGui::SetNextItemWidth(fieldW);
        if (ImGui::BeginCombo("##mode", cur)) {
            for (int i = 0; i < 3; ++i)
                if (ImGui::Selectable(kNames[i], c.mode == kIds[i]))
                    c.mode = kIds[i];
            ImGui::EndCombo();
        }
    }
    setupLabel("Password", labelW);
    inputString("##password", c.password, "open to everybody", fieldW - 90 * w.scale,
                w.showPassword ? 0 : ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::Checkbox("Show", &w.showPassword);
    ImGui::EndChild();

    // Footer
    ImGui::Dummy(ImVec2(0, 4 * w.scale));
    const auto finish = [&](bool start) {
        w.host.postSettings(setupSettings(c), true, start && !w.snap.listening);
        w.setup = false;
        w.setupInit = false;
    };
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.34f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.46f, 0.18f, 1.0f));
    if (ImGui::Button(w.snap.listening ? "Finish" : "Finish and start the server", ImVec2(250 * w.scale, 0)))
        finish(true);
    ImGui::PopStyleColor(2);
    tooltip("Saves the answers to the settings file and opens the server.");
    if (!w.snap.listening) {
        ImGui::SameLine();
        if (ImGui::Button("Finish without starting", ImVec2(210 * w.scale, 0)))
            finish(false);
        tooltip("Saves the answers; Start in the window opens the server later.");
    }
    if (w.setupCancel) {
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * w.scale, 0))) {
            w.setup = false;
            w.setupInit = false;
        }
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kMuted, "Saved to %s. Settings > Run setup opens this again.",
                       w.snap.configPath.empty() ? "server.ini" : w.snap.configPath.c_str());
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
    collectPicker(w);
    selfTest(w);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Drakan Server", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (w.setup) {
        const float logH = std::max(120 * w.scale, ImGui::GetContentRegionAvail().y * 0.18f);
        ImGui::BeginChild("setupPage", ImVec2(0, -logH - ImGui::GetStyle().ItemSpacing.y), ImGuiChildFlags_None);
        drawSetup(w);
        ImGui::EndChild();
        drawConsole(w, logH);
        drawPopups(w);
        ImGui::End();
        return;
    }
    drawHeader(w);
    ImGui::Dummy(ImVec2(0, 2 * w.scale));
    const float consoleH = std::max(155 * w.scale, ImGui::GetContentRegionAvail().y * 0.28f);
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
        if (ImGui::BeginTabItem("Maps", nullptr, pick("maps"))) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawMaps(w);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Co-op", nullptr, pick("coop"))) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawCoop(w);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Mods", nullptr, pick("mods"))) {
            ImGui::Dummy(ImVec2(0, 2 * w.scale));
            drawMods(w);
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

IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;
Window* g_window = nullptr;

// Writes the back buffer to a PNG file (the window self test's screenshots: they work when the screen is off or the
// window is covered, unlike a capture from outside).
void saveBackBuffer(const std::string& file) {
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
        return;
    D3D11_TEXTURE2D_DESC td = {};
    back->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (SUCCEEDED(g_device->CreateTexture2D(&td, nullptr, &staging)) && staging) {
        g_context->CopyResource(staging, back);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
            IWICImagingFactory* wic = nullptr;
            IWICStream* stream = nullptr;
            IWICBitmapEncoder* enc = nullptr;
            IWICBitmapFrameEncode* frame = nullptr;
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; // what the PNG encoder takes
            if (SUCCEEDED(
                    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
                SUCCEEDED(wic->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromFilename(wideFromUtf8(file).c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
                SUCCEEDED(frame->SetSize(td.Width, td.Height)) && SUCCEEDED(frame->SetPixelFormat(&fmt))) {
                std::vector<uint8_t> rows(static_cast<size_t>(td.Width) * td.Height * 4);
                for (UINT y = 0; y < td.Height; ++y) {
                    std::memcpy(&rows[static_cast<size_t>(y) * td.Width * 4],
                                static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                                static_cast<size_t>(td.Width) * 4);
                    for (UINT x = 0; x < td.Width; ++x) {
                        uint8_t* px = &rows[(static_cast<size_t>(y) * td.Width + x) * 4];
                        std::swap(px[0], px[2]); // RGBA back buffer -> BGRA
                        px[3] = 255;
                    }
                }
                if (SUCCEEDED(frame->WritePixels(td.Height, td.Width * 4, static_cast<UINT>(rows.size()), rows.data())))
                    if (SUCCEEDED(frame->Commit()))
                        enc->Commit();
            }
            for (IUnknown* u : std::initializer_list<IUnknown*>{frame, enc, stream, wic})
                if (u)
                    u->Release();
            g_context->Unmap(staging, 0);
        }
        staging->Release();
    }
    back->Release();
}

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

namespace {
// A self test picture is only ever written to a .png file: whoever sets the variable cannot have the window overwrite
// server.ini, a save or a program with its picture.
bool pngName(const std::string& item) {
    const std::string file = item.substr(item.find('@') + 1);
    if (file.size() < 5)
        return false;
    std::string ext = file.substr(file.size() - 4);
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".png";
}
} // namespace

int runServerWindow(ServerHost& host, bool setup) {
    Window w(host);
    w.setup = setup;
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
            else if (item.rfind("shot=", 0) == 0 && item.find('@') != std::string::npos && pngName(item))
                w.testShots.emplace_back(std::atof(item.c_str() + 5), item.substr(item.find('@') + 1));
            else if (item.rfind("focus=", 0) == 0)
                w.testFocus = item.substr(6);
            else if (item.rfind("map=", 0) == 0)
                w.selectedMap = item.substr(4);
            else if (item.rfind("click=", 0) == 0 && item.find('@') != std::string::npos) {
                const std::string at = item.substr(item.find('@') + 1);
                const size_t comma = at.find(',');
                if (comma != std::string::npos)
                    w.testClicks.push_back({std::atof(item.c_str() + 6), static_cast<float>(std::atof(at.c_str())),
                                            static_cast<float>(std::atof(at.c_str() + comma + 1))});
            } else if (item == "setup")
                w.setup = true;
            else if (item.rfind("close=", 0) == 0)
                w.testCloseAfter = std::atof(item.c_str() + 6);
            pos = end + 1;
        }
    }

    std::thread serverThread([&host] { host.run(); });
    // COM for the image decoder (the file pickers run on a thread of their own).
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));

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
        if (com)
            CoUninitialize();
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
        if (!w.testClicks.empty() && ImGui::GetTime() - w.testStart >= w.testClicks.front().at) {
            Window::TestClick& c = w.testClicks.front();
            io.AddMousePosEvent(c.x, c.y);
            io.AddMouseButtonEvent(0, c.phase == 0);
            if (++c.phase == 2)
                w.testClicks.erase(w.testClicks.begin());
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
        if (!w.testShots.empty() && ImGui::GetTime() - w.testStart >= w.testShots.front().first) {
            saveBackBuffer(w.testShots.front().second);
            w.testShots.erase(w.testShots.begin());
        }
        g_swap->Present(1, 0);
    }

    // The server thread tells the players and closes; the window goes away first so closing feels immediate.
    ShowWindow(w.hwnd, SW_HIDE);
    host.requestQuit();
    serverThread.join();
    if (g_picker.thread.joinable()) // a picker still open: it closes with the window
        g_picker.thread.detach();
    releasePictures();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroyDevice();
    DestroyWindow(w.hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    if (com)
        CoUninitialize();
    g_window = nullptr;
    return 0;
}

} // namespace drakan::server
