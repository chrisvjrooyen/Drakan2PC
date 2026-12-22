#pragma once
// The entries of a CSM1 palette in GS memory. They lie in the first 16x16 pixels of the page at CBP (buffer width 1),
// so where each entry is depends only on the pixel format and the palette size: one table per case instead of a
// coordinate computed per entry (the larger levels load 1,500 to 2,000 palettes a frame).
#include "gs_internal.h"
#include "gs_pixel_pages.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace gsr::clut_load {

inline constexpr uint32_t kPageBytes = 8192;

struct Table {
    std::array<uint16_t, 256> at{}; // byte offset in the page of entry j
};

// Pixel of entry j: 256 entries fill 16x16 with entries 8..15 and 16..23 of every 32 exchanged; 16 entries are one row
// of 16 (16-bit formats) or two rows of 8.
constexpr void entryPixel(uint32_t j, bool is8, bool is16, uint32_t& x, uint32_t& y) {
    if (is8) {
        const uint32_t r = (j & ~0x18u) | ((j & 8u) << 1) | ((j & 0x10u) >> 1);
        x = r & 15;
        y = r >> 4;
    } else if (is16) {
        x = j & 15;
        y = 0;
    } else {
        x = j & 7;
        y = (j >> 3) & 31;
    }
}

template <uint32_t Psm>
Table makeTable(bool is8, bool is16) {
    const auto& offsets = pixel_pages::Page<Psm>::offsets();
    Table t;
    for (uint32_t j = 0; j < (is8 ? 256u : 16u); ++j) {
        uint32_t x = 0, y = 0;
        entryPixel(j, is8, is16, x, y);
        t.at[j] = (uint16_t)offsets[y * 64u + x];
    }
    return t;
}

// psm: PSM_CT32, PSM_CT24 (same places), PSM_CT16 or PSM_CT16S.
inline const Table& table(uint32_t psm, bool is8) {
    static const Table ct32[2] = {makeTable<PSM_CT32>(false, false), makeTable<PSM_CT32>(true, false)};
    static const Table ct16[2] = {makeTable<PSM_CT16>(false, true), makeTable<PSM_CT16>(true, true)};
    static const Table ct16s[2] = {makeTable<PSM_CT16S>(false, true), makeTable<PSM_CT16S>(true, true)};
    return psm == PSM_CT16 ? ct16[is8] : psm == PSM_CT16S ? ct16s[is8] : ct32[is8];
}

// Reads the palette at block `cbp` into `out` (256 or 16 entries). False, nothing done: the page wraps around the end
// of the memory.
inline bool load(const uint8_t* vram, uint32_t vramBytes, uint32_t cbp, uint32_t psm, bool is8, uint32_t* out) {
    const size_t base = (size_t)cbp * 256u;
    if (base + kPageBytes > vramBytes)
        return false;
    const uint8_t* page = vram + base;
    const uint16_t* at = table(psm, is8).at.data();
    const uint32_t count = is8 ? 256 : 16;
    if (psm == PSM_CT16 || psm == PSM_CT16S) {
        for (uint32_t j = 0; j < count; ++j) {
            uint16_t v;
            std::memcpy(&v, page + at[j], 2);
            out[j] = v;
        }
    } else {
        const uint32_t mask = psm == PSM_CT24 ? 0xFFFFFFu : 0xFFFFFFFFu;
        for (uint32_t j = 0; j < count; ++j) {
            uint32_t v;
            std::memcpy(&v, page + at[j], 4);
            out[j] = v & mask;
        }
    }
    return true;
}

} // namespace gsr::clut_load
