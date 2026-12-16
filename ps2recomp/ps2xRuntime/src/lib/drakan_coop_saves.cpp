// Co-op saves kept by a dedicated server: upload after a slot save, load a launched one (drakan_coop_saves.h).
#include "drakan_coop_saves.h"
#include "Kernel/Stubs/MemoryCard.h"
#include "drakan_game.h"
#include "drakan_lifecycle.h"
#include "drakan_region.h"
#include "hle/SaveBundle.h"
#include "ps2_runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>

namespace drakan_coop_saves {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// The save writer returns once its files are written; the network thread still waits this long after the last write
// (a level exit writes the left level's state and the new save one after the other) before it reads the slot.
constexpr auto kSettle = std::chrono::milliseconds(1500);

struct Pending {
    fs::path folder;
    int slot = 0;
    Clock::time_point at;
};

std::mutex g_m;
std::atomic<bool> g_uploading{false};
std::optional<Pending> g_pending;       // g_m
std::vector<hle::saves::File> g_launch; // g_m
bool g_haveLaunch = false;              // g_m

std::string slotPrefix() {
    return std::string(drakan_region::build().saveId) + "Slot";
}

std::string utf8Name(const fs::path& p) {
    const std::u8string u = p.filename().u8string();
    return std::string(u.begin(), u.end());
}

// A folder path without a trailing separator, so two spellings of one folder compare equal.
fs::path folderOf(const fs::path& p) {
    const fs::path n = p.lexically_normal();
    return n.has_filename() ? n : n.parent_path();
}

std::string utf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The slot number of `folder` when it is a numbered slot folder of `root` (1..99), else 0.
int slotNumber(const fs::path& root, const fs::path& folder) {
    const std::string name = utf8Name(folder), prefix = slotPrefix();
    if (folder.parent_path() != root || name.size() <= prefix.size() || name.size() > prefix.size() + 2 ||
        name.compare(0, prefix.size(), prefix) != 0 ||
        name.find_first_not_of("0123456789", prefix.size()) != std::string::npos)
        return 0;
    return std::atoi(name.c_str() + prefix.size());
}

void onSaveWritten(const drakan_lifecycle::Event& e) {
    if (!g_uploading.load() || !e.ok || e.path.empty())
        return;
    const int port = e.path.starts_with("mc1:") || e.path.starts_with("MC1:");
    const fs::path file = ps2_stubs::mcHostPath(port, e.path);
    const fs::path root = ps2_stubs::mcHostPath(port, "/");
    const int slot = slotNumber(folderOf(root), folderOf(file.parent_path()));
    if (slot == 0)
        return; // the level-start save at the card root, a settings file: not a slot save
    std::lock_guard<std::mutex> l(g_m);
    g_pending = Pending{file.parent_path(), slot, Clock::now()};
}

bool readFile(const fs::path& p, size_t limit, std::vector<uint8_t>& out) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > limit)
        return false;
    std::ifstream f(p, std::ios::binary);
    out.resize(static_cast<size_t>(size));
    f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<size_t>(f.gcount()) == out.size();
}

std::string levelOf(const std::string& stem, const std::vector<std::string>& levels) {
    for (const std::string& l : levels)
        if (l == stem)
            return l;
    for (const std::string& l : levels)
        if (hle::saves::stemNamesLevel(stem, l))
            return l;
    return {};
}

} // namespace

void install() {
    if (!drakan_lifecycle::installed())
        return;
    drakan_lifecycle::subscribe(drakan_lifecycle::Kind::AfterSaveWrite, onSaveWritten);
}

void setUploading(bool on) {
    if (g_uploading.exchange(on) == on || on)
        return;
    std::lock_guard<std::mutex> l(g_m);
    g_pending.reset();
}

bool takeUpload(const std::vector<std::string>& levels, Upload& out) {
    Pending p;
    {
        std::lock_guard<std::mutex> l(g_m);
        if (!g_pending || Clock::now() - g_pending->at < kSettle || drakan_lifecycle::transitionActive())
            return false;
        p = *g_pending;
        g_pending.reset();
    }
    using hle::saves::FileKind;
    std::vector<hle::saves::File> files;
    std::string saveStem;
    std::error_code ec;
    for (fs::directory_iterator it(p.folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!fs::is_regular_file(it->symlink_status(e2)))
            continue;
        hle::saves::File f;
        f.name = utf8Name(it->path());
        std::string stem;
        const FileKind kind = hle::saves::classifyName(f.name, &stem);
        if (kind == FileKind::None || (kind != FileKind::Icon && levelOf(stem, levels).empty()))
            continue; // previews, the folder icon, another game's files
        std::string err;
        if (!readFile(it->path(), hle::saves::kMaxSaveFileBytes, f.data) || !hle::saves::checkFile(f, levels, err)) {
            std::fprintf(stderr, "[coop-saves] slot %d: '%s' not uploaded (%s)\n", p.slot, f.name.c_str(),
                         err.empty() ? "unreadable or too large" : err.c_str());
            return false;
        }
        if (kind == FileKind::Save)
            saveStem = stem;
        files.push_back(std::move(f));
    }
    // A pack record goes only with its save or level state.
    files.erase(std::remove_if(files.begin(), files.end(),
                               [&](const hle::saves::File& f) {
                                   if (hle::saves::classifyName(f.name) != FileKind::Record)
                                       return false;
                                   const std::string base = f.name.substr(0, f.name.size() - 5);
                                   return std::none_of(files.begin(), files.end(),
                                                       [&](const hle::saves::File& o) { return o.name == base; });
                               }),
                files.end());
    const auto saves = std::count_if(files.begin(), files.end(), [](const hle::saves::File& f) {
        return hle::saves::classifyName(f.name) == FileKind::Save;
    });
    std::string err;
    if (saves != 1 || !hle::saves::pack(files, out.blob, err)) {
        std::fprintf(stderr, "[coop-saves] slot %d: not uploaded (%s)\n", p.slot,
                     saves != 1 ? "the slot does not hold exactly one save" : err.c_str());
        return false;
    }
    out.level = levelOf(saveStem, levels);
    out.label = p.slot == 33 ? std::string("Quicksave") : "Save slot " + std::to_string(p.slot);
    std::fprintf(stderr, "[coop-saves] slot %d: %zu files, %zu bytes of '%s' packed for the server\n", p.slot,
                 files.size(), out.blob.size(), out.level.c_str());
    return true;
}

bool acceptLaunchSave(const std::vector<uint8_t>& blob, const std::string& matchLevel,
                      const std::vector<std::string>& levels, std::string& err) {
    std::vector<hle::saves::File> files;
    std::string stem, why;
    if (!hle::saves::unpack(blob, levels, files, stem, why)) {
        std::fprintf(stderr, "[coop-saves] the server's save was refused: %s\n", why.c_str());
        err = "The server's save could not be used";
        return false;
    }
    if (!hle::saves::stemNamesLevel(stem, matchLevel)) {
        std::fprintf(stderr, "[coop-saves] the server's save is in '%s', the match in '%s': refused\n", stem.c_str(),
                     matchLevel.c_str());
        err = "The server's save is not in the match's level";
        return false;
    }
    std::lock_guard<std::mutex> l(g_m);
    g_launch = std::move(files);
    g_haveLaunch = true;
    std::fprintf(stderr, "[coop-saves] the server's save of '%s' passed every check (%zu files)\n", stem.c_str(),
                 g_launch.size());
    return true;
}

bool haveLaunchSave() {
    std::lock_guard<std::mutex> l(g_m);
    return g_haveLaunch;
}

void dropLaunchSave() {
    std::lock_guard<std::mutex> l(g_m);
    g_launch.clear();
    g_haveLaunch = false;
}

int installLaunchSave(std::string& err) {
    std::vector<hle::saves::File> files;
    {
        std::lock_guard<std::mutex> l(g_m);
        if (!g_haveLaunch) {
            err = "no save";
            return 0;
        }
        files = std::move(g_launch);
        g_launch.clear();
        g_haveLaunch = false;
    }
    const fs::path root = PS2Runtime::getIoPaths().mcRoot;
    const std::string card = utf8Name(root);
    if (!drakan_game::serverCardInUse() || root.empty() || !card.ends_with("_coop.server")) {
        err = "the server card is not in use";
        return 0;
    }
    const fs::path slot = root / (slotPrefix() + std::to_string(kSlot));
    std::error_code ec;
    // Only this folder is written: its own files go first (an older server save), a link or a folder inside it stops.
    const fs::file_status st = fs::symlink_status(slot, ec);
    if (fs::exists(st)) {
        if (!fs::is_directory(st)) {
            err = "the server card's slot is not a folder";
            return 0;
        }
        for (fs::directory_iterator it(slot, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!fs::is_regular_file(it->symlink_status(e2))) {
                err = "the server card's slot holds something else";
                return 0;
            }
            fs::remove(it->path(), e2);
        }
    }
    fs::create_directories(slot, ec);
    if (ec) {
        err = "the server card's slot could not be made";
        return 0;
    }
    std::vector<fs::path> written;
    for (const hle::saves::File& f : files) {
        const fs::path target = slot / fs::path(std::u8string(f.name.begin(), f.name.end()));
        // unpack() allowed only plain slot file names; this is the last word before a byte is written.
        bool ok = target.parent_path() == slot && utf8Name(target) == f.name;
        if (ok) {
            std::ofstream o(target, std::ios::binary | std::ios::trunc);
            o.write(reinterpret_cast<const char*>(f.data.data()), static_cast<std::streamsize>(f.data.size()));
            o.close();
            ok = static_cast<bool>(o);
            written.push_back(target);
        }
        if (!ok) {
            for (const fs::path& p : written)
                fs::remove(p, ec);
            err = "the save could not be written";
            return 0;
        }
    }
    std::fprintf(stderr, "[coop-saves] the server's save is in %s (%zu files)\n", utf8(slot).c_str(), files.size());
    return kSlot;
}

} // namespace drakan_coop_saves
