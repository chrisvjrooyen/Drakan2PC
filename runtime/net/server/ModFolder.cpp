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

// Reads the manifest of one pack: the archive's directory, then the one manifest entry when it is small enough.
bool readManifest(const std::filesystem::path& path, hle::mods::Manifest& m, std::string& error) {
    std::string err;
    const std::shared_ptr<hle::mods::ModArchive> archive = hle::mods::openArchive(common::utf8FromPath(path), err);
    if (!archive) {
        error = err.empty() ? "cannot open it" : err;
        return false;
    }
    for (const char* name : {"mod.toml", "mod.json"}) {
        for (const hle::mods::ModArchive::Item& item : archive->list()) {
            if (lower(item.path) != name)
                continue;
            if (item.size > kMaxManifestBytes) {
                error = std::string(name) + " is too large";
                return false;
            }
            std::vector<hle::u8> bytes;
            if (!archive->read(item.path, bytes) || bytes.size() > kMaxManifestBytes) {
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
        if (!readManifest(p, m, error)) {
            pack.error = shown(error);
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
        for (const std::string& l : m.levels)
            if (pack.levels.size() < 256)
                pack.levels.push_back(shown(l, net::kMaxLevelLength));
        if (pack.id.empty())
            pack.error = "the manifest has no id";
        out.push_back(std::move(pack));
    }
    return out;
}

} // namespace drakan::server
