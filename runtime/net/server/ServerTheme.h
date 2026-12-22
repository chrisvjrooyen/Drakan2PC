#pragma once

#include "imgui.h"

namespace drakan::server {

struct Fonts {
    ImFont* body = nullptr;
    ImFont* bold = nullptr;
    ImFont* title = nullptr;
    ImFont* big = nullptr;
    ImFont* mono = nullptr;
};

// Both faces live in the same atlas so a live preview never invalidates a widget or rebuilds GPU resources.
void loadFonts(Fonts& retro, Fonts& pages, float scale);

struct ServerTheme {
    bool pages = false;
    ImVec4 gold, bronze, text, muted, background, panel, raised, selected, border, field, log;
    ImVec4 red, green, amber;

    void apply(bool usePages, float scale, const Fonts& fonts);
    void surface(ImVec2 topLeft, ImVec2 bottomRight, float scale) const;
    void bevel() const;
    void heading(const Fonts& fonts, float scale, const char* text) const;
    bool tab(const char* label, bool selectedTab, ImVec2 size, float scale) const;
    void trim(ImVec2 topLeft, ImVec2 bottomRight, float scale) const;
};

} // namespace drakan::server
