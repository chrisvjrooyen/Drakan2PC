#include "SaveStore.h"

#include "common/Path.h"
#include "net/Protocol.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace drakan::server {

namespace fs = std::filesystem;

namespace {

constexpr const char* kMagic = "DRAKAN-SERVER-SAVE 1";
constexpr const char* kExtension = ".dsave";

// A link, a junction or any other reparse point: never used as a save folder or file.
bool isLink(const fs::path& p) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(p, ec)))
        return true;
#ifdef _WIN32
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

// `p` is inside `dir` once both are made absolute and normal.
bool inside(const fs::path& dir, const fs::path& p) {
    std::error_code ec;
    const fs::path d = fs::weakly_canonical(fs::absolute(dir, ec), ec);
    const fs::path f = fs::weakly_canonical(fs::absolute(p, ec), ec);
    if (ec)
        return false;
    auto di = d.begin(), fi = f.begin();
    for (; di != d.end(); ++di, ++fi)
        if (fi == f.end() || *di != *fi)
            return false;
    return fi != f.end();
}

std::string oneLine(const std::string& s, size_t max) {
    std::string out = net::cleanText(s);
    return out.substr(0, max);
}

std::string nowText(const char* format) {
    const std::time_t t = std::time(nullptr);
    char buf[40];
    std::strftime(buf, sizeof buf, format, std::localtime(&t));
    return buf;
}

// The level's code for a file name: "Level 3B - Crystal Mine" -> "3B", else its letters and digits.
std::string levelTag(const std::string& level) {
    std::string src = level;
    if (src.rfind("Level ", 0) == 0) {
        const size_t dash = src.find(" - ");
        src = src.substr(6, dash == std::string::npos ? std::string::npos : dash - 6);
    }
    std::string out;
    for (const char c : src)
        if (std::isalnum(static_cast<unsigned char>(c)) && out.size() < 16)
            out += c;
    return out.empty() ? "save" : out;
}

// A name store() made for an upload ("2026-12-16 21-04-05 3B", "... 3B 2"). Only these are pruned: a save the admin
// named (rename, import) is never pushed out by uploads, which a world owner can send as often as the budget allows.
bool automaticName(const std::string& name) {
    static const std::regex pattern(R"(\d{4}-\d{2}-\d{2} \d{2}-\d{2}-\d{2} [A-Za-z0-9]{1,16}( \d{1,2})?)");
    return std::regex_match(name, pattern);
}

bool parseHeader(const std::string& text, SaveInfo& info, uint64_t& bytes, size_t& headerSize) {
    if (text.rfind(kMagic, 0) != 0)
        return false;
    const size_t end = text.find("\n\n");
    if (end == std::string::npos || end + 2 > kMaxSaveHeaderBytes)
        return false;
    headerSize = end + 2;
    std::istringstream in(text.substr(0, end));
    std::string line;
    std::getline(in, line); // the magic
    bool haveBytes = false;
    while (std::getline(in, line)) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        const std::string key = line.substr(0, colon);
        const std::string value = oneLine(line.substr(std::min(line.size(), colon + 2)), 200);
        if (key == "campaign")
            info.campaign = value;
        else if (key == "level")
            info.level = value;
        else if (key == "label")
            info.label = value;
        else if (key == "date")
            info.date = value;
        else if (key == "players")
            info.players = value;
        else if (key == "bytes") {
            char* e = nullptr;
            const unsigned long long v = std::strtoull(value.c_str(), &e, 10);
            haveBytes = e != value.c_str() && *e == '\0' && v >= 1 && v <= net::kMaxSaveBytes;
            bytes = v;
        }
    }
    return haveBytes;
}

bool readBounded(const fs::path& p, size_t max, std::string& out) {
    std::error_code ec;
    if (isLink(p) || !fs::is_regular_file(p, ec))
        return false;
    const uintmax_t size = fs::file_size(p, ec);
    if (ec || size > max)
        return false;
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    out.assign(static_cast<size_t>(size), '\0');
    in.read(out.data(), static_cast<std::streamsize>(size));
    return static_cast<uintmax_t>(in.gcount()) == size;
}

} // namespace

std::string campaignFolder(const std::string& campaignId) {
    std::string out;
    for (const char c : campaignId)
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    while (!out.empty() && out.front() == '.')
        out.erase(out.begin()); // never "." or ".."
    return out.empty() ? "drakan" : out.substr(0, 32);
}

bool validSaveName(const std::string& name) {
    if (name.empty() || name.size() > kMaxSaveNameLength)
        return false;
    bool letter = false;
    for (const char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != ' ' && c != '_' && c != '-')
            return false;
        letter = letter || c != ' ';
    }
    return letter && name.front() != ' ' && name.back() != ' ';
}

std::string SaveStore::folder(const std::string& campaignId, bool create, std::string& error) const {
    const fs::path root = common::pathFromUtf8(root_.empty() ? "saves" : root_);
    const fs::path dir = root / campaignFolder(campaignId);
    std::error_code ec;
    if (create) {
        fs::create_directories(dir, ec);
#ifndef _WIN32
        fs::permissions(root, fs::perms::owner_all, fs::perm_options::replace, ec);
        fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
#endif
    }
    if (isLink(root) || isLink(dir)) {
        error = "the saves folder is a link; the server does not use it";
        return {};
    }
    if (!fs::is_directory(dir, ec)) {
        if (create)
            error = "cannot create the saves folder " + common::utf8FromPath(dir);
        return {};
    }
    return common::utf8FromPath(dir);
}

std::vector<SaveInfo> SaveStore::list(const std::string& campaignId, std::string& error) const {
    std::vector<SaveInfo> out;
    const std::string dir = folder(campaignId, false, error);
    if (dir.empty())
        return out;
    std::error_code ec;
    for (fs::directory_iterator it(common::pathFromUtf8(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        if (common::utf8FromPath(p.extension()) != kExtension || isLink(p))
            continue;
        const std::string name = common::utf8FromPath(p.stem());
        if (!validSaveName(name))
            continue;
        std::ifstream in(p, std::ios::binary);
        std::string head(kMaxSaveHeaderBytes, '\0');
        in.read(head.data(), static_cast<std::streamsize>(head.size()));
        head.resize(static_cast<size_t>(in.gcount()));
        SaveInfo info;
        size_t headerSize = 0;
        if (!parseHeader(head, info, info.bytes, headerSize))
            continue;
        info.name = name;
        info.campaign = campaignFolder(campaignId);
        out.push_back(std::move(info));
        if (out.size() >= kMaxSavesListed)
            break;
    }
    std::sort(out.begin(), out.end(), [](const SaveInfo& a, const SaveInfo& b) {
        return a.date != b.date ? a.date > b.date : a.name > b.name;
    });
    return out;
}

bool SaveStore::write(const std::string& dir, const std::string& name, const SaveInfo& info,
                      const std::vector<uint8_t>& data, std::string& error) const {
    const fs::path d = common::pathFromUtf8(dir);
    const fs::path target = d / common::pathFromUtf8(name + kExtension);
    const fs::path temp = d / common::pathFromUtf8(name + kExtension + ".part");
    if (!inside(d, target) || isLink(target) || isLink(temp)) {
        error = "refused to write " + name;
        return false;
    }
    std::string text = std::string(kMagic) + "\n";
    text += "campaign: " + oneLine(info.campaign, 64) + "\n";
    text += "level: " + oneLine(info.level, net::kMaxLevelLength) + "\n";
    text += "label: " + oneLine(info.label, net::kMaxSaveLabelLength) + "\n";
    text += "date: " + oneLine(info.date, 32) + "\n";
    text += "players: " + oneLine(info.players, 400) + "\n";
    text += "bytes: " + std::to_string(data.size()) + "\n\n";
    std::error_code ec;
    fs::remove(temp, ec);
#ifndef _WIN32
    // Owner only, never through a link planted in the folder.
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        error = "cannot write " + name;
        return false;
    }
    ::close(fd);
#endif
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!out) {
            error = "cannot write " + name;
            fs::remove(temp, ec);
            return false;
        }
    }
    fs::rename(temp, target, ec);
    if (ec) {
        fs::remove(temp, ec);
        error = "cannot write " + name;
        return false;
    }
    return true;
}

void SaveStore::prune(const std::string& campaignId, unsigned keep, const std::string& protect) const {
    std::string error;
    std::vector<SaveInfo> all = list(campaignId, error);
    std::erase_if(all, [&](const SaveInfo& s) { return !automaticName(s.name) || s.name == protect; });
    const std::string dir = folder(campaignId, false, error);
    if (dir.empty())
        return;
    for (size_t i = std::max<size_t>(keep, 1); i < all.size(); ++i) {
        std::error_code ec;
        const fs::path p = common::pathFromUtf8(dir) / common::pathFromUtf8(all[i].name + kExtension);
        if (inside(common::pathFromUtf8(dir), p) && !isLink(p))
            fs::remove(p, ec);
    }
}

bool SaveStore::store(const std::string& campaignId, const std::string& level, const std::string& label,
                      const std::string& players, const std::vector<uint8_t>& data, unsigned keep, std::string& name,
                      std::string& error, const std::string& protect) const {
    if (data.empty() || data.size() > net::kMaxSaveBytes) {
        error = "the save is empty or too large";
        return false;
    }
    const std::string dir = folder(campaignId, true, error);
    if (dir.empty())
        return false;
    const std::string base = nowText("%Y-%m-%d %H-%M-%S") + " " + levelTag(level);
    name = base;
    std::error_code ec;
    for (int n = 2; fs::exists(common::pathFromUtf8(dir) / common::pathFromUtf8(name + kExtension), ec); ++n) {
        if (n > 99) {
            error = "too many saves this second";
            return false;
        }
        name = base + " " + std::to_string(n);
    }
    SaveInfo info;
    info.campaign = campaignFolder(campaignId);
    info.level = level;
    info.label = label;
    info.players = players;
    info.date = nowText("%Y-%m-%d %H:%M:%S");
    if (!write(dir, name, info, data, error))
        return false;
    prune(campaignId, keep, protect);
    return true;
}

bool SaveStore::read(const std::string& campaignId, const std::string& name, std::vector<uint8_t>& data, SaveInfo& info,
                     std::string& error) const {
    if (!validSaveName(name)) {
        error = "no save '" + oneLine(name, 64) + "' (saves lists them)";
        return false;
    }
    const std::string dir = folder(campaignId, false, error);
    if (dir.empty()) {
        if (error.empty())
            error = "no saves yet";
        return false;
    }
    const fs::path p = common::pathFromUtf8(dir) / common::pathFromUtf8(name + kExtension);
    std::string text;
    if (!inside(common::pathFromUtf8(dir), p) || !readBounded(p, kMaxSaveHeaderBytes + net::kMaxSaveBytes, text)) {
        error = "no save '" + name + "' (saves lists them)";
        return false;
    }
    size_t headerSize = 0;
    if (!parseHeader(text, info, info.bytes, headerSize) || text.size() - headerSize != info.bytes) {
        error = "the save '" + name + "' is damaged";
        return false;
    }
    info.name = name;
    info.campaign = campaignFolder(campaignId);
    data.assign(text.begin() + static_cast<std::ptrdiff_t>(headerSize), text.end());
    return true;
}

bool SaveStore::remove(const std::string& campaignId, const std::string& name, std::string& error) const {
    std::vector<uint8_t> data;
    SaveInfo info;
    if (!read(campaignId, name, data, info, error))
        return false;
    const fs::path p = common::pathFromUtf8(folder(campaignId, false, error)) / common::pathFromUtf8(name + kExtension);
    std::error_code ec;
    if (!fs::remove(p, ec)) {
        error = "cannot delete '" + name + "'";
        return false;
    }
    return true;
}

bool SaveStore::rename(const std::string& campaignId, const std::string& name, const std::string& newName,
                       std::string& error) const {
    if (!validSaveName(newName)) {
        error = "a save name is 1 to 48 letters, digits, spaces, '_' and '-'";
        return false;
    }
    std::vector<uint8_t> data;
    SaveInfo info;
    if (!read(campaignId, name, data, info, error))
        return false;
    const fs::path dir = common::pathFromUtf8(folder(campaignId, false, error));
    const fs::path from = dir / common::pathFromUtf8(name + kExtension);
    const fs::path to = dir / common::pathFromUtf8(newName + kExtension);
    std::error_code ec;
    if (fs::exists(to, ec)) {
        error = "a save called '" + newName + "' already exists";
        return false;
    }
    if (!inside(dir, to)) {
        error = "refused";
        return false;
    }
    fs::rename(from, to, ec);
    if (ec) {
        error = "cannot rename '" + name + "'";
        return false;
    }
    return true;
}

bool SaveStore::import(const std::string& campaignId, const std::string& file, unsigned keep, std::string& name,
                       std::string& error) const {
    std::string text;
    const fs::path src = common::pathFromUtf8(file);
    if (!readBounded(src, kMaxSaveHeaderBytes + net::kMaxSaveBytes, text)) {
        error = "cannot read " + oneLine(file, 200) + " (a .dsave file of at most 4 MB)";
        return false;
    }
    SaveInfo info;
    size_t headerSize = 0;
    if (!parseHeader(text, info, info.bytes, headerSize) || text.size() - headerSize != info.bytes) {
        error = oneLine(file, 200) + " is not a server save (.dsave)";
        return false;
    }
    if (campaignFolder(info.campaign) != campaignFolder(campaignId)) {
        error = "that save is of the campaign '" + info.campaign + "', not '" + campaignFolder(campaignId) + "'";
        return false;
    }
    const std::string dir = folder(campaignId, true, error);
    if (dir.empty())
        return false;
    std::string stem;
    for (const char c : common::utf8FromPath(src.stem()))
        if ((std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '_' || c == '-') &&
            stem.size() < kMaxSaveNameLength - 3)
            stem += c;
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    while (!stem.empty() && stem.front() == ' ')
        stem.erase(stem.begin());
    if (!validSaveName(stem))
        stem = "imported";
    name = stem;
    std::error_code ec;
    for (int n = 2; fs::exists(common::pathFromUtf8(dir) / common::pathFromUtf8(name + kExtension), ec); ++n) {
        if (n > 99) {
            error = "too many saves with that name";
            return false;
        }
        name = stem + " " + std::to_string(n);
    }
    const std::vector<uint8_t> data(text.begin() + static_cast<std::ptrdiff_t>(headerSize), text.end());
    info.date = nowText("%Y-%m-%d %H:%M:%S"); // newest: the import is never the first to be pruned
    if (!write(dir, name, info, data, error))
        return false;
    prune(campaignId, keep, {});
    return true;
}

} // namespace drakan::server
