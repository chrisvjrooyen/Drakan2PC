#pragma once
// Pictures of the menu pages that an HD pack made from the disc holds: content hash, size and how the menus draw them.
// Built ahead even when the player never opened a menu (menu_pictures.h). No picture data.
#include <cstdint>

namespace gsr {

struct MenuPictureId {
    uint64_t hash;
    uint32_t w, h, mxl, psm, clamp, ui;
};
constexpr MenuPictureId kMenuPictureList[] = {
    {0x04bf14c7b051c141ull, 32, 32, 0, 19, 0, 0},   {0x0950e4424cc7dd66ull, 256, 256, 4, 19, 5, 1},
    {0x250b3fb0cba33d7cull, 256, 256, 4, 19, 5, 1}, {0x2ca46f8a975e9e38ull, 256, 256, 0, 1, 5, 1},
    {0x3d7202d7d8b7115full, 256, 256, 0, 1, 5, 1},  {0x4f7ee3d0edc23360ull, 256, 256, 0, 1, 5, 1},
    {0x588d402d3095ac3bull, 256, 256, 4, 19, 5, 1}, {0x61f1ea6689f638d7ull, 256, 256, 4, 19, 5, 1},
    {0x7af6fa6fc6248ceeull, 128, 128, 0, 19, 0, 0}, {0x8014deab66c288d9ull, 256, 256, 4, 19, 5, 1},
    {0x9810e71247d924e8ull, 256, 256, 0, 1, 5, 1},  {0xa4bad8032ea71476ull, 128, 128, 0, 19, 0, 0},
    {0xa5920da4508df067ull, 256, 256, 0, 19, 5, 1}, {0xb3cdb49737930d6dull, 256, 256, 0, 1, 5, 1},
    {0xb9e17ca14755d740ull, 128, 128, 0, 19, 5, 0}, {0xb9e17ca14755d740ull, 128, 128, 0, 19, 5, 1},
    {0xc3a7d0ee7cab038bull, 32, 32, 0, 19, 0, 1},   {0xc8510996fa9fec60ull, 32, 32, 0, 19, 0, 0},
    {0xca98d7a40194f788ull, 16, 16, 0, 19, 5, 1},   {0xcc3822bc2ef0d2ccull, 64, 64, 3, 19, 5, 0},
    {0xce000a7fd2216f1cull, 256, 256, 0, 1, 5, 1},  {0xddba95a5303adaa4ull, 256, 256, 4, 19, 5, 1},
    {0xe2d9746d4179a874ull, 64, 64, 0, 19, 0, 0},   {0xe2d9746d4179a874ull, 64, 64, 0, 19, 5, 0},
    {0xe3195510685706fcull, 32, 32, 2, 1, 5, 1},    {0xe6198b903c7586d8ull, 32, 32, 0, 19, 5, 0},
    {0xe6198b903c7586d8ull, 32, 32, 0, 19, 5, 1},   {0xe685d1321fff6114ull, 64, 64, 0, 19, 5, 1},
};

} // namespace gsr
