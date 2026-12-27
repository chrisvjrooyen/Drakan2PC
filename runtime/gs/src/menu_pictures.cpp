#include "menu_pictures.h"

#include "gs_texup.h"
#include "menu_picture_list.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>

namespace gsr {
namespace {
constexpr char kMagic[8] = {'D', 'R', 'K', 'M', 'E', 'N', 'U', '1'};
struct Head {
    uint64_t hash;
    uint32_t w, h, mxl, psm, clamp, ui;
};
static_assert(sizeof(Head) == 32);
struct Close {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, Close>;

bool write(std::FILE* f, const MenuPicture& p) {
    const Head head{p.hash, p.w, p.h, p.mxl, p.psm, p.clamp, p.ui};
    return std::fwrite(&head, sizeof(head), 1, f) == 1 &&
           std::fwrite(p.pixels.data(), 4, p.pixels.size(), f) == p.pixels.size();
}
} // namespace

std::vector<MenuPicture> MenuPictures::open(const std::string& path) {
    path_ = path;
    known_.clear();
    bytes_ = 0;
    std::vector<MenuPicture> list;
    bool rewrite = true; // missing, foreign or damaged
    if (File f{std::fopen(path.c_str(), "rb")}) {
        char magic[8];
        if (std::fread(magic, 8, 1, f.get()) == 1 && !std::memcmp(magic, kMagic, 8)) {
            rewrite = false;
            Head head;
            for (size_t got; (got = std::fread(&head, 1, sizeof(head), f.get())) != 0;) {
                MenuPicture p{head.hash, head.w, head.h, head.mxl, head.psm, head.clamp, head.ui, {}};
                if (got != sizeof(head) || !p.w || !p.h || p.w > 1024 || p.h > 1024 || p.mxl > 6) {
                    rewrite = true;
                    break;
                }
                p.pixels.resize(size_t(p.w) * p.h);
                if (std::fread(p.pixels.data(), 4, p.pixels.size(), f.get()) != p.pixels.size() ||
                    texup::hashContent(p.pixels.data(), p.w, p.h) != p.hash) {
                    rewrite = true;
                    break;
                }
                bytes_ += p.pixels.size() * 4;
                list.push_back(std::move(p));
            }
        }
    }
    if (list.size() > kMaxPictures * 3 / 4 || bytes_ > kMaxBytes / 4 * 3) {
        list.erase(list.begin(), list.begin() + std::ptrdiff_t(list.size() / 2));
        rewrite = true;
    }
    bytes_ = 0;
    for (const auto& p : list) {
        known_.insert(keyOf(p));
        bytes_ += p.pixels.size() * 4;
    }
    if (rewrite) {
        const std::string part = path + ".part";
        bool ok = false;
        if (File f{std::fopen(part.c_str(), "wb")}) {
            ok = std::fwrite(kMagic, 8, 1, f.get()) == 1;
            for (const auto& p : list)
                ok = ok && write(f.get(), p);
        }
        std::remove(path.c_str());
        if (!ok || std::rename(part.c_str(), path.c_str()) != 0)
            path_.clear(); // nowhere to write: this session only uses what it read
    }
    // Older than everything remembered. Without pixels: only an HD pack image can be built from these.
    std::vector<MenuPicture> all;
    for (const auto& id : kMenuPictureList)
        all.push_back({id.hash, id.w, id.h, id.mxl, id.psm, id.clamp, id.ui, {}});
    all.insert(all.end(), std::make_move_iterator(list.begin()), std::make_move_iterator(list.end()));
    return all;
}

bool MenuPictures::note(const MenuPicture& p) {
    if (path_.empty() || known_.size() >= kMaxPictures || bytes_ + size_t(p.w) * p.h * 4 > kMaxBytes ||
        !known_.insert(keyOf(p)).second)
        return false;
    bytes_ += size_t(p.w) * p.h * 4;
    return true;
}

void MenuPictures::append(const MenuPicture& p) {
    std::lock_guard<std::mutex> lock(file_);
    if (File f{std::fopen(path_.c_str(), "ab")})
        write(f.get(), p);
}

} // namespace gsr
