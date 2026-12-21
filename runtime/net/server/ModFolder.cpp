#include "ModFolder.h"

#include "common/Path.h"
#include "hle/ModPack.h"

#include <algorithm>
#include <filesystem>

namespace drakan::server {

namespace {

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Shown text from a pack: no control characters, bounded.
std::string shown(const std::string& s, size_t max = 200) {
    return net::cleanText(s).substr(0, max);
}

// Read one small manifest from the archive directory shared with the optional map reader.
bool readManifest(const hle::mods::ModArchive& archive, const std::vector<hle::mods::ModArchive::Item>& entries,
                  hle::mods::Manifest& m, std::string& error) {
    std::string err;
    for (const char* name : {"mod.toml", "mod.json"}) {
        for (const auto& item : entries) {
            if (lower(item.path) != name)
                continue;
            if (item.size > kMaxManifestBytes) {
                error = std::string(name) + " is too large";
                return false;
            }
            std::vector<hle::u8> bytes;
            if (!archive.read(item.path, bytes) || bytes.size() > kMaxManifestBytes) {
                error = std::string("cannot read ") + name;
                return false;
            }
            const std::string text(bytes.begin(), bytes.end());
            if (!hle::mods::parseManifest(text, std::string(name) == "mod.json", m, err)) {
                error = err;
                return false;
            }
            return true;
        }
    }
    error = "no mod.toml or mod.json";
    return false;
}

} // namespace

bool readMapPack(const std::string& path, std::vector<net::MapDefinitions>& maps, std::string& error) {
    const auto archive = hle::mods::openArchive(path, error);
    if (!archive)
        return false;
    const auto entries = archive->list();
    hle::mods::Manifest manifest;
    if (!readManifest(*archive, entries, manifest, error))
        return false;
    if (manifest.id.empty() || manifest.id.size() > net::kMaxModIdLength) {
        error = "the manifest needs a multiplayer pack id";
        return false;
    }
    constexpr size_t kMaxMapBytes = 1024 * 1024;
    constexpr size_t kMaxPackBytes = 8 * kMaxMapBytes;
    constexpr size_t kMaxFiles = 256;
    const size_t start = maps.size();
    size_t total = 0;
    for (const auto& item : entries) {
        const std::string name = lower(item.path);
        if (name.size() <= 9 || name.compare(0, 5, "maps/") != 0 || name.find('/', 5) != std::string::npos ||
            name.compare(name.size() - 4, 4, ".ini") != 0)
            continue;
        std::vector<hle::u8> bytes;
        if (maps.size() - start >= kMaxFiles || item.size > kMaxMapBytes || item.size > kMaxPackBytes - total ||
            !archive->read(item.path, bytes) || bytes.size() != item.size) {
            maps.resize(start);
            error = "unreadable or oversized map definitions at " + shown(item.path);
            return false;
        }
        total += bytes.size();
        maps.push_back({path + "/" + item.path, std::string(bytes.begin(), bytes.end()), manifest.id,
                        lower(manifest.campaign) == "ootf" ? "Drakan 1" : ""});
    }
    if (maps.size() == start) {
        error = "no maps/*.ini definitions in this pack";
        return false;
    }
    return true;
}

std::vector<net::ServerModPack> scanModFolder(const std::string& folder) {
    std::vector<net::ServerModPack> out;
    std::error_code ec;
    const std::filesystem::path dir = common::pathFromUtf8(folder.empty() ? "mods" : folder);
    if (!std::filesystem::is_directory(dir, ec))
        return out;
    std::vector<std::filesystem::path> entries;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path p = it->path();
        if (std::filesystem::is_symlink(it->symlink_status(ec)))
            continue; // never follow a link out of the folder
        const bool zip = it->is_regular_file(ec) && lower(common::utf8FromPath(p.extension())) == ".zip";
        if (zip || it->is_directory(ec))
            entries.push_back(p);
        if (entries.size() >= kMaxModPacks)
            break;
    }
    std::sort(entries.begin(), entries.end());
    for (const std::filesystem::path& p : entries) {
        net::ServerModPack pack;
        pack.file = shown(common::utf8FromPath(p.filename()), 128);
        hle::mods::Manifest m;
        std::string error;
        const auto archive = hle::mods::openArchive(common::utf8FromPath(p), error);
        if (!archive || !readManifest(*archive, archive->list(), m, error)) {
            pack.error = error.empty() ? "cannot open it" : shown(error);
            out.push_back(std::move(pack));
            continue;
        }
        pack.id = shown(m.id, net::kMaxModIdLength);
        pack.name = shown(m.name);
        pack.version = shown(m.version, 32);
        pack.description = shown(m.description, 400);
        if (!m.campaign.empty()) {
            pack.campaign = shown(m.campaign, net::kMaxCampaignIdLength);
            pack.campaignName = shown(m.campaignName.empty() ? m.name : m.campaignName);
            pack.campaignStart = shown(m.campaignStart, net::kMaxLevelLength);
            pack.campaignDescription = shown(m.campaignDescription, 400);
        }
        for (const std::string& l : m.levels) {
            // The converted campaign manifest also registers the versus levels. Recognize their title suffixes
            // without opening any map files during a mods-folder scan.
            if (lower(m.campaign) == "ootf") {
                const auto name = lower(l);
                if (name.ends_with(" (air)") || name.ends_with(" (ground)") || name.ends_with(" (mod)"))
                    continue;
            }
            if (pack.levels.size() < 256)
                pack.levels.push_back(shown(l, net::kMaxLevelLength));
        }
        if (pack.id.empty())
            pack.error = "the manifest has no id";
        out.push_back(std::move(pack));
    }
    return out;
}

} // namespace drakan::server
