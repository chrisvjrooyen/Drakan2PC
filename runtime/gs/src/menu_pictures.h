#pragma once
// The pictures the menu pages used, remembered between sessions (Config::menuPictureFile). A page's pictures are built
// before its first draw so that it is sharp at once (setupUpscale), which stalled the game when the page opened. With
// this list the renderer builds them on the worker threads after its start, long before the page is opened.
// The file holds the game's own decoded pictures, so it stays on the player's PC like the HD pack.
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace gsr {

struct MenuPicture {
    uint64_t hash = 0; // texup::hashContent of the pixels
    uint32_t w = 0, h = 0, mxl = 0;
    uint32_t psm = 0, clamp = 0; // TEX0.PSM and the wrap modes (CLAMP bits 0..3) it was drawn with
    uint32_t ui = 0;             // drawn as a 1:1 sprite
    std::vector<uint32_t> pixels;
};

class MenuPictures {
public:
    static constexpr size_t kMaxPictures = 1024, kMaxBytes = 32u << 20;

    // Pictures to build ahead, the least wanted first: the built-in list (no pixels), then the file's.
    // Reads the file; a damaged or cut off tail is ignored. Keeps only the newer half of a nearly full file.
    std::vector<MenuPicture> open(const std::string& path);
    // Render thread: true when the picture is new and should be handed to append().
    bool note(const MenuPicture& picture);
    // Any thread.
    void append(const MenuPicture& picture);

private:
    using Key = std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, uint32_t>;
    static Key keyOf(const MenuPicture& p) { return {p.hash, p.mxl, p.psm, p.clamp, p.ui}; }
    std::string path_;
    std::set<Key> known_;
    size_t bytes_ = 0;
    std::mutex file_;
};

} // namespace gsr
