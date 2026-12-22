#include "ServerTheme.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace drakan::server {
namespace {

#include "gelasio/gelasio_bold.inc"
#include "gelasio/gelasio_regular.inc"

ImVec4 rgb(unsigned hex, float opacity = 1.0f) {
    return {float(hex >> 16) / 255, float((hex >> 8) & 255) / 255, float(hex & 255) / 255, opacity};
}

void diamond(ImDrawList* dl, ImVec2 center, float r, ImU32 color) {
    const float x = center.x, y = center.y;
    dl->AddQuadFilled({x, y - r}, {x + r, y}, {x, y + r}, {x - r, y}, color);
}

// A seamless patch of hammered metal. Bake the low relief once, alongside the fonts, without a disc or art pack.
constexpr int kTile = 256;
ImVec2 g_uv0, g_uv1;

void bakeMetal(ImFontAtlas& atlas) {
    const int id = atlas.AddCustomRectRegular(kTile, kTile);
    unsigned char* pixels = nullptr;
    int width, height;
    atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
    const auto* rect = atlas.GetCustomRectByIndex(id);
    atlas.CalcCustomRectUV(rect, &g_uv0, &g_uv1);
    const auto grain = [](unsigned x, unsigned y) {
        uint32_t n = x * 65537u + y * 131u;
        n = (n ^ (n >> 13)) * 0x85ebca6bu;
        return int((n ^ (n >> 16)) & 255) - 128;
    };
    for (int y = 0; y < kTile; ++y) {
        for (int x = 0; x < kTile; ++x) {
            int shade = 0;
            for (int step : {1, 4, 16, 64}) {
                const auto row = [&](int j) {
                    const int a = grain(x / step, j);
                    const int b = grain((x / step + 1) % (kTile / step), j);
                    return a + (b - a) * (x % step) / step;
                };
                const int a = row(y / step), b = row((y / step + 1) % (kTile / step));
                shade += a + (b - a) * (y % step) / step;
            }
            unsigned char* pixel = pixels + 4 * ((rect->Y + y) * width + rect->X + x);
            pixel[0] = pixel[1] = pixel[2] = static_cast<unsigned char>(std::clamp(110 + shade / 3, 0, 255));
            pixel[3] = 255;
        }
    }
}

} // namespace

void loadFonts(Fonts& retro, Fonts& pages, float scale) {
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    atlas.Clear();
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    retro.body = atlas.AddFontFromMemoryCompressedBase85TTF(GelasioRegular_compressed_data_base85, 17 * scale, &cfg);
    const auto bold = [&](float size) {
        return atlas.AddFontFromMemoryCompressedBase85TTF(GelasioBold_compressed_data_base85, size * scale, &cfg);
    };
    retro.bold = bold(17);
    retro.big = bold(21);
    retro.title = bold(30);
    char windir[MAX_PATH] = {};
    GetWindowsDirectoryA(windir, MAX_PATH);
    const auto systemFont = [&](const char* file, float size, ImFont* fallback) {
        const std::string path = std::string(windir) + "\\Fonts\\" + file;
        if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES)
            if (ImFont* font = atlas.AddFontFromFileTTF(path.c_str(), size * scale, &cfg))
                return font;
        return fallback;
    };
    retro.mono = systemFont("consola.ttf", 15, nullptr);
    if (!retro.mono) {
        ImFontConfig d;
        d.SizePixels = 13 * scale;
        retro.mono = atlas.AddFontDefault(&d);
    }
    pages.mono = retro.mono;
    pages.body = systemFont("segoeui.ttf", 18, retro.body);
    pages.bold = systemFont("seguisb.ttf", 18, retro.bold);
    pages.big = systemFont("pala.ttf", 23, retro.big);
    pages.title = systemFont("georgiab.ttf", 28, retro.title);
    bakeMetal(atlas);
}

void ServerTheme::apply(bool usePages, float scale, const Fonts& fonts) {
    pages = usePages;
    ImGui::GetIO().FontDefault = fonts.body;
    // The site palette follows docs/site/assets/site.css. Retro uses dark stone, burnished brass and red enamel.
    gold = rgb(pages ? 0xf1bd73 : 0xffce76);
    bronze = rgb(pages ? 0xe4ae77 : 0xd3a768);
    text = rgb(pages ? 0xf6efe6 : 0xf9e9c6);
    muted = rgb(pages ? 0xb7b2be : 0xc4b6a2);
    background = rgb(pages ? 0x0e0f18 : 0x100f10);
    panel = rgb(pages ? 0x181925 : 0x181512);
    raised = rgb(pages ? 0x302632 : 0x4c3526);
    selected = rgb(pages ? 0x482538 : 0x723120);
    border = rgb(pages ? 0x454050 : 0x80603e);
    field = rgb(pages ? 0x12131e : 0x141211);
    log = rgb(pages ? 0x10111b : 0x110f0e);
    red = rgb(pages ? 0xff9a93 : 0xff9277);
    green = rgb(pages ? 0x85ddbb : 0xa2dc83);
    amber = rgb(0xffb75f);

    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowPadding = {14, 11};
    st.FramePadding = {9, 5};
    st.ItemSpacing = {9, 6};
    st.ItemInnerSpacing = {7, 5};
    st.CellPadding = {7, 4};
    st.ScrollbarSize = 13;
    st.ChildRounding = st.FrameRounding = st.PopupRounding = st.GrabRounding = pages ? 5.0f : 1.0f;
    st.ScrollbarRounding = pages ? 6.0f : 1.0f;
    st.WindowBorderSize = 0;
    st.ChildBorderSize = st.FrameBorderSize = 1;
    st.ScaleAllSizes(scale);
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = muted;
    c[ImGuiCol_WindowBg] = background;
    c[ImGuiCol_ChildBg] = c[ImGuiCol_MenuBarBg] = c[ImGuiCol_PopupBg] = panel;
    c[ImGuiCol_Border] = c[ImGuiCol_Separator] = border;
    c[ImGuiCol_BorderShadow] = pages ? rgb(0, 0) : rgb(0, 0.65f);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_TitleBg] = field;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_TitleBgActive] = raised;
    c[ImGuiCol_FrameBgActive] = selected;
    c[ImGuiCol_ScrollbarBg] = rgb(0, 0.15f);
    c[ImGuiCol_ScrollbarGrab] = pages ? rgb(0x63576a) : border;
    c[ImGuiCol_ScrollbarGrabHovered] = c[ImGuiCol_SliderGrab] = bronze;
    c[ImGuiCol_ScrollbarGrabActive] = c[ImGuiCol_SliderGrabActive] = c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_Button] = rgb(pages ? 0x292634 : 0x3d3025);
    c[ImGuiCol_ButtonHovered] = rgb(pages ? 0x433349 : 0x63412a);
    c[ImGuiCol_ButtonActive] = c[ImGuiCol_Header] = selected;
    c[ImGuiCol_HeaderHovered] = raised;
    c[ImGuiCol_HeaderActive] = selected;
    c[ImGuiCol_TableHeaderBg] = rgb(pages ? 0x292634 : 0x392e24);
    c[ImGuiCol_TableBorderStrong] = border;
    c[ImGuiCol_TableBorderLight] = rgb(pages ? 0x383341 : 0x46392c);
    c[ImGuiCol_TableRowBgAlt] = rgb(0xffefda, 0.032f);
    c[ImGuiCol_TextSelectedBg] = rgb(0xe0a250, 0.35f);
    c[ImGuiCol_ModalWindowDimBg] = rgb(0, 0.65f);
    c[ImGuiCol_NavCursor] = gold;
}

void ServerTheme::surface(ImVec2 a, ImVec2 b, float scale) const {
    if (pages)
        return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float tile = kTile * scale;
    dl->PushClipRect(a, b, true);
    for (float y = a.y; y < b.y; y += tile)
        for (float x = a.x; x < b.x; x += tile)
            dl->AddImage(ImGui::GetIO().Fonts->TexID, {x, y}, {x + tile, y + tile}, g_uv0, g_uv1,
                         IM_COL32(255, 228, 195, 36));
    dl->AddRectFilledMultiColor(a, b, IM_COL32(255, 215, 158, 7), IM_COL32(255, 215, 158, 7), IM_COL32(0, 0, 0, 65),
                                IM_COL32(0, 0, 0, 65));
    dl->PopClipRect();
}

void ServerTheme::bevel() const {
    if (pages || !ImGui::IsItemVisible())
        return;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const bool down = ImGui::IsItemActive();
    const ImU32 light = ImGui::GetColorU32(rgb(0xffdc9a, ImGui::IsItemHovered() ? 0.57f : 0.29f));
    const ImU32 dark = ImGui::GetColorU32(rgb(0, 0.62f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine({a.x + 1, a.y + 1}, {b.x - 2, a.y + 1}, down ? dark : light);
    dl->AddLine({a.x + 1, a.y + 1}, {a.x + 1, b.y - 2}, down ? dark : light);
    dl->AddLine({a.x + 1, b.y - 2}, {b.x - 2, b.y - 2}, down ? light : dark);
    dl->AddLine({b.x - 2, a.y + 1}, {b.x - 2, b.y - 2}, down ? light : dark);
}

void ServerTheme::trim(ImVec2 a, ImVec2 b, float scale) const {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRect(a, b, ImGui::GetColorU32(border), pages ? 5 * scale : 0, 0, scale);
    if (pages)
        return;
    const float inset = 4 * scale;
    a.x += inset;
    a.y += inset;
    b.x -= inset;
    b.y -= inset;
    dl->AddRect(a, b, IM_COL32(218, 161, 87, 110));
    for (const ImVec2 p : {a, ImVec2(a.x, b.y), ImVec2(b.x, a.y), b}) {
        diamond(dl, p, inset, IM_COL32(63, 41, 24, 255));
        diamond(dl, p, inset * 0.72f, ImGui::GetColorU32(bronze));
        diamond(dl, {p.x, p.y - scale}, scale, IM_COL32(255, 238, 185, 255));
    }
}

void ServerTheme::heading(const Fonts& fonts, float scale, const char* label) const {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float inset = pages ? 0 : 15 * scale;
    ImFont* face = fonts.big;
    const float size = face->FontSize;
    const float y = p.y + size * 0.53f;
    if (!pages) {
        diamond(dl, {p.x + 5 * scale, y}, 5 * scale, ImGui::GetColorU32(bronze));
        diamond(dl, {p.x + 5 * scale, y}, 3 * scale, IM_COL32(129, 33, 19, 255));
    }
    const ImVec2 bounds = face->CalcTextSizeA(size, FLT_MAX, width - inset, label);
    dl->AddText(face, size, {p.x + inset, p.y}, ImGui::GetColorU32(gold), label, nullptr, width - inset);
    const float start = inset + bounds.x + 12 * scale;
    if (start < width && bounds.y <= size)
        dl->AddLine({p.x + start, y}, {p.x + width, y}, ImGui::GetColorU32(border), scale);
    ImGui::Dummy({0, bounds.y + 3 * scale});
}

bool ServerTheme::tab(const char* label, bool active, ImVec2 size, float scale) const {
    // Keep the native button's keyboard focus, navigation and hit area under the themed face.
    const bool pressed = ImGui::Button("##tab", size);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (pages) {
        dl->AddRectFilled(a, b, ImGui::GetColorU32(hot ? raised : background));
        dl->AddLine({a.x, b.y - scale}, {b.x, b.y - scale}, ImGui::GetColorU32(active ? gold : border),
                    (active ? 2 : 1) * scale);
    } else {
        const ImU32 top = ImGui::GetColorU32(active ? rgb(0x973d25) : hot ? rgb(0x63432a) : rgb(0x403a33));
        const ImU32 bottom = ImGui::GetColorU32(active ? rgb(0x48150e) : hot ? rgb(0x302218) : rgb(0x1b1918));
        dl->AddRectFilledMultiColor(a, b, top, top, bottom, bottom);
        surface(a, b, scale);
        const ImU32 edge = ImGui::GetColorU32(active || hot ? gold : border);
        dl->AddRect(a, b, edge, 0, 0, scale);
        dl->AddLine({a.x + scale, a.y + 2 * scale}, {b.x - scale, a.y + 2 * scale}, IM_COL32(255, 220, 145, 80));
        if (active)
            for (float x : {a.x + 12 * scale, b.x - 12 * scale})
                diamond(dl, {x, (a.y + b.y) / 2}, 4 * scale, edge);
    }
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 p((a.x + b.x - ts.x) / 2, (a.y + b.y - ts.y) / 2);
    if (!pages)
        dl->AddText({p.x + scale, p.y + scale}, IM_COL32_BLACK, label);
    dl->AddText(p, ImGui::GetColorU32(active || hot ? gold : text), label);
    return pressed;
}

} // namespace drakan::server
