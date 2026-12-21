#include "ServerSetup.h"

#include "ModFolder.h"

#include "common/Path.h"
#include "hle/IsoFs.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <istream>
#include <ostream>
#include <sstream>

namespace drakan::server {

namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> out;
    std::string item;
    std::istringstream in(text);
    while (std::getline(in, item, ','))
        if (const std::string t = trim(item); !t.empty())
            out.push_back(t);
    return out;
}

std::string joinList(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v)
        out += (out.empty() ? "" : ", ") + s;
    return out;
}

bool isFile(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool isDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

bool readSmallFile(const fs::path& p, std::string& text, size_t max = 1 << 20) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    text.assign(max, '\0');
    in.read(text.data(), static_cast<std::streamsize>(max));
    text.resize(static_cast<size_t>(in.gcount()));
    return true;
}

// `key = value` of an ini text (the first one, any section); empty when absent.
std::string iniLookup(const std::string& text, const std::string& key) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#' || t[0] == '[')
            continue;
        const size_t eq = t.find('=');
        if (eq != std::string::npos && lower(trim(t.substr(0, eq))) == key) {
            std::string v = trim(t.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                v = v.substr(1, v.size() - 2);
            return v;
        }
    }
    return {};
}

// A Drakan*.iso in `dir` (the game's own fallback when drakan.ini names none).
std::string findIsoIn(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = lower(common::utf8FromPath(it->path().filename()));
        if (name.rfind("drakan", 0) == 0 && name.size() > 4 && name.substr(name.size() - 4) == ".iso" &&
            it->is_regular_file(ec))
            return common::utf8FromPath(it->path());
    }
    return {};
}

} // namespace

bool setupNeeded(const ServerSettings& s) {
    const std::string v = lower(s.get("setup-done"));
    return !(v == "yes" || v == "1" || v == "true" || v == "on");
}

GameFolderInfo scanGameFolder(const std::string& folder) {
    GameFolderInfo info;
    if (trim(folder).empty()) {
        info.error = "no folder given";
        return info;
    }
    const fs::path root = common::pathFromUtf8(trim(folder));
    if (!isDir(root)) {
        info.error = "the folder does not exist";
        return info;
    }
    const fs::path ini = root / "drakan.ini";
    info.found = isFile(root / "drakan.exe") || isFile(ini);
    if (!info.found) {
        info.error = "no drakan.exe or drakan.ini in this folder (choose the folder you start the game from)";
        return info;
    }
    std::string text;
    if (readSmallFile(ini, text)) {
        const std::string iso = iniLookup(text, "iso");
        if (!iso.empty()) {
            fs::path p = common::pathFromUtf8(iso);
            if (p.is_relative())
                p = root / p;
            if (isFile(p))
                info.iso = common::utf8FromPath(p);
        }
    }
    // The game's own search: next to the exe, then the parent folders.
    fs::path dir = root;
    for (int i = 0; info.iso.empty() && i < 4 && !dir.empty(); ++i) {
        info.iso = findIsoIn(dir);
        if (dir.parent_path() == dir)
            break;
        dir = dir.parent_path();
    }
    if (isDir(root / "mods"))
        info.modsFolder = common::utf8FromPath(root / "mods");
    if (isFile(root / "mp_maps.ini"))
        info.mapPack = common::utf8FromPath(root / "mp_maps.ini");
    if (readSmallFile(root / "mods" / "mods.ini", text)) {
        std::istringstream in(text);
        std::string line;
        bool inMods = false;
        while (std::getline(in, line)) {
            const std::string t = trim(line);
            if (t.empty() || t[0] == ';' || t[0] == '#')
                continue;
            if (t[0] == '[') {
                inMods = lower(t) == "[mods]";
                continue;
            }
            const size_t eq = t.find('=');
            if (!inMods || eq == std::string::npos)
                continue;
            const std::string v = lower(trim(t.substr(eq + 1)));
            if (v == "on" || v == "yes" || v == "1" || v == "true")
                info.enabledMods.push_back(trim(t.substr(0, eq)));
        }
    }
    return info;
}

std::string bootFileFromSystemCnf(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || lower(trim(line.substr(0, eq))) != "boot2")
            continue;
        std::string v = trim(line.substr(eq + 1));
        const size_t colon = v.find(':');
        if (colon != std::string::npos)
            v = v.substr(colon + 1);
        while (!v.empty() && (v.front() == '\\' || v.front() == '/'))
            v.erase(v.begin());
        const size_t semi = v.find(';');
        if (semi != std::string::npos)
            v.resize(semi);
        const size_t slash = v.find_last_of("\\/");
        if (slash != std::string::npos)
            v = v.substr(slash + 1);
        std::transform(v.begin(), v.end(), v.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return trim(v);
    }
    return {};
}

DiscInfo detectDisc(const std::string& isoPath) {
    DiscInfo d;
    if (trim(isoPath).empty()) {
        d.error = "no disc image given";
        return d;
    }
    if (!isFile(common::pathFromUtf8(trim(isoPath)))) {
        d.error = "the file does not exist";
        return d;
    }
    hle::IsoFs iso;
    std::string err;
    if (!iso.openIso(trim(isoPath), &err)) {
        d.error = "not a readable disc image" + (err.empty() ? std::string() : " (" + err + ")");
        return d;
    }
    hle::IsoFs::Node n;
    if (!iso.findKey("SYSTEM.CNF", n) || n.dir || n.size > 4096) {
        d.error = "the image has no SYSTEM.CNF (not a PlayStation 2 disc)";
        return d;
    }
    const std::vector<hle::u8> bytes = iso.readAll(n);
    d.boot = bootFileFromSystemCnf(std::string(bytes.begin(), bytes.end()));
    for (const net::KnownDiscProfile& p : net::knownDiscProfiles())
        if (d.boot == p.boot)
            d.profile = &p;
    if (!d.profile)
        d.error = d.boot.empty() ? "SYSTEM.CNF names no boot file"
                                 : "boot file " + d.boot +
                                       " is not a disc of Drakan: The Ancients' Gates the PC "
                                       "port knows";
    return d;
}

std::vector<std::pair<std::string, std::string>> setupSettings(const SetupChoices& c) {
    return {
        {"game-folder", c.gameFolder},
        {"iso", c.iso},
        {"mods-folder", c.modsFolder},
        {"maps", joinList(c.mapPacks)},
        {"profile-hash", c.profile},
        {"required-mods", joinList(c.requiredMods)},
        {"mods", joinList(c.shownMods)},
        {"name", c.name},
        {"port", c.port},
        {"mode", c.mode},
        {"password", c.password},
        {"setup-done", "yes"},
    };
}

SetupChoices setupDefaults(const ServerSettings& s) {
    SetupChoices c;
    c.gameFolder = s.get("game-folder");
    c.iso = s.get("iso");
    c.modsFolder = s.get("mods-folder");
    c.mapPacks = s.mapFiles();
    c.profile = s.get("profile-hash");
    c.requiredMods = splitList(s.get("required-mods"));
    c.shownMods = splitList(s.get("mods"));
    c.name = s.get("name");
    c.port = s.get("port");
    c.mode = s.get("mode");
    c.password = s.get("password");
    if (!c.gameFolder.empty())
        applyGameFolder(c, scanGameFolder(c.gameFolder), false);
    return c;
}

void applyGameFolder(SetupChoices& c, const GameFolderInfo& info, bool replace) {
    if (!info.found)
        return;
    const bool defaultMods = c.modsFolder.empty() || c.modsFolder == "mods";
    if (!info.iso.empty() && (replace || c.iso.empty()))
        c.iso = info.iso;
    if (!info.modsFolder.empty() && (replace || defaultMods))
        c.modsFolder = info.modsFolder;
    if (!info.mapPack.empty() && std::find(c.mapPacks.begin(), c.mapPacks.end(), info.mapPack) == c.mapPacks.end())
        c.mapPacks.push_back(info.mapPack);
    if (!info.iso.empty() && (replace || c.profile.empty()))
        if (const DiscInfo d = detectDisc(info.iso); d.profile)
            c.profile = d.profile->id;
}

// ---- text console --------------------------------------------------------------------------------------------------

namespace {

struct Asker {
    std::istream& in;
    std::ostream& out;
    bool quit = false;

    // Asks; Enter keeps `current`. False when the input ended or the admin typed quit.
    bool ask(const std::string& question, const std::string& current, std::string& answer, bool secret = false) {
        out << question;
        if (!current.empty())
            out << " [" << (secret ? std::string("(set)") : current) << "]";
        out << ": " << std::flush;
        std::string line;
        if (!std::getline(in, line)) {
            quit = true;
            return false;
        }
        line = trim(line);
        if (lower(line) == "quit" || lower(line) == "exit") {
            quit = true;
            return false;
        }
        answer = line.empty() ? current : (lower(line) == "none" || line == "-" ? std::string() : line);
        return true;
    }
};

std::string unquote(std::string s) {
    s = trim(s);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = s.substr(1, s.size() - 2);
    return s;
}

// "1, 3" -> the chosen items of `items` (1-based); ids or names typed instead of numbers are taken as they are.
std::vector<std::string> pickItems(const std::string& answer, const std::vector<std::string>& items) {
    std::vector<std::string> out;
    for (const std::string& w : splitList(answer)) {
        char* end = nullptr;
        const unsigned long n = std::strtoul(w.c_str(), &end, 10);
        std::string item = (end && *end == '\0' && n >= 1 && n <= items.size()) ? items[n - 1] : w;
        if (std::find(out.begin(), out.end(), item) == out.end())
            out.push_back(item);
    }
    return out;
}

bool validSetting(const std::string& key, const std::string& value, std::string& error) {
    net::DedicatedServerConfig scratch = net::defaultDedicatedServerConfig();
    return net::applyServerSetting(scratch, key, value, error);
}

} // namespace

bool runConsoleSetup(ServerSettings& s, std::istream& in, std::ostream& out) {
    Asker a{in, out};
    SetupChoices c = setupDefaults(s);
    std::string v;
    out << "\nDrakan Server first-time setup. The server starts once it is done.\n"
           "Press Enter to keep the value in [brackets], type `none` to clear it, `quit` to leave without starting.\n";

    // 1. The game folder.
    out << "\n1/5  The game folder: the Drakan PC folder you start the game from (with drakan.exe). The server takes\n"
           "     the disc image, the mods folder and your map pack from it; it never runs the game.\n";
    for (;;) {
        if (!a.ask("     Game folder", c.gameFolder, v))
            return false;
        v = unquote(v);
        if (v.empty()) {
            c.gameFolder.clear();
            break;
        }
        const GameFolderInfo info = scanGameFolder(v);
        if (!info.found) {
            out << "     " << info.error << "\n";
            continue;
        }
        c.gameFolder = v;
        applyGameFolder(c, info, true);
        out << "     disc image: " << (info.iso.empty() ? "(none found)" : info.iso) << "\n"
            << "     mods folder: " << (info.modsFolder.empty() ? "(none)" : info.modsFolder) << "\n"
            << "     map pack: " << (info.mapPack.empty() ? "(none)" : info.mapPack) << "\n";
        break;
    }

    // 2. The disc and the required disc profile.
    out << "\n2/5  The disc image (.iso). Only its SYSTEM.CNF is read, to tell which disc players need.\n";
    const net::KnownDiscProfile* detected = nullptr;
    for (;;) {
        if (!a.ask("     Disc image", c.iso, v))
            return false;
        v = unquote(v);
        if (v.empty()) {
            c.iso.clear();
            break;
        }
        if (!isFile(common::pathFromUtf8(v))) {
            out << "     the file does not exist\n";
            continue;
        }
        const DiscInfo d = detectDisc(v);
        if (!d.profile) {
            out << "     " << d.error << "; choose the required disc profile yourself\n";
        } else {
            out << "     this is the " << d.profile->label << " disc\n";
            detected = d.profile;
        }
        c.iso = v;
        break;
    }
    const auto& discs = net::knownDiscProfiles();
    out << "     Required disc profile (players whose game was built from another disc are refused):\n"
           "       0) any disc\n";
    for (size_t i = 0; i < discs.size(); ++i)
        out << "       " << i + 1 << ") " << discs[i].label << "\n";
    std::string current = detected ? detected->id : c.profile;
    for (;;) {
        if (!a.ask("     Choice (a number, pal, usa, any or a hash)", current.empty() ? "any" : current, v))
            return false;
        char* end = nullptr;
        const unsigned long n = std::strtoul(v.c_str(), &end, 10);
        if (!v.empty() && end && *end == '\0' && n <= discs.size())
            v = n == 0 ? "any" : discs[n - 1].id;
        std::string error;
        if (!validSetting("profile-hash", v, error)) {
            out << "     " << error << "\n";
            continue;
        }
        c.profile = lower(v) == "any" ? std::string() : v;
        break;
    }

    // 3. Mod packs.
    out << "\n3/5  Mod packs. The server reads only each pack's description (its manifest).\n";
    for (;;) {
        if (!a.ask("     Mods folder", c.modsFolder, v))
            return false;
        v = unquote(v);
        if (!v.empty() && !isDir(common::pathFromUtf8(v))) {
            out << "     the folder does not exist\n";
            continue;
        }
        c.modsFolder = v;
        break;
    }
    const std::vector<net::ServerModPack> packs = scanModFolder(c.modsFolder.empty() ? "mods" : c.modsFolder);
    std::vector<std::string> ids, names;
    for (const net::ServerModPack& p : packs) {
        if (!p.error.empty()) {
            out << "       -) " << p.file << ": cannot be read (" << p.error << ")\n";
            continue;
        }
        ids.push_back(p.id);
        names.push_back(p.name.empty() ? p.id : p.name);
        out << "       " << ids.size() << ") " << names.back() << "  (" << p.id
            << (p.version.empty() || p.version == "0" ? "" : ", " + p.version)
            << (p.campaign.empty() ? "" : ", campaign " + p.campaign) << ")\n";
    }
    if (ids.empty()) {
        out << "       (no mod packs in this folder)\n";
    } else {
        for (;;) {
            if (!a.ask("     Required packs (numbers or ids, comma separated)", joinList(c.requiredMods), v))
                return false;
            const std::vector<std::string> chosen = pickItems(v, ids);
            std::string error;
            if (!validSetting("required-mods", joinList(chosen), error)) {
                out << "     " << error << "\n";
                continue;
            }
            c.requiredMods = chosen;
            break;
        }
        for (;;) {
            if (!a.ask("     Packs shown in server lists (numbers or names; none = the required ones)",
                       joinList(c.shownMods), v))
                return false;
            const std::vector<std::string> chosen = pickItems(v, names);
            std::string error;
            if (!validSetting("mods", joinList(chosen), error)) {
                out << "     " << error << "\n";
                continue;
            }
            c.shownMods = chosen;
            break;
        }
    }

    // 4. Map packs.
    out << "\n4/5  Map packs: mp_maps.ini or ZIP/folder packs containing maps/*.ini. Players need these packs for "
           "versus matches.\n";
    for (;;) {
        if (!a.ask("     Map pack files (comma separated)", joinList(c.mapPacks), v))
            return false;
        std::vector<std::string> files;
        std::string missing;
        for (const std::string& f : splitList(v)) {
            files.push_back(unquote(f));
            if (!isFile(common::pathFromUtf8(files.back())) && !isDir(common::pathFromUtf8(files.back())))
                missing = files.back();
        }
        if (!missing.empty()) {
            out << "     cannot find " << missing << "\n";
            continue;
        }
        c.mapPacks = files;
        break;
    }

    // 5. The basics.
    out << "\n5/5  The server.\n";
    const auto askChecked = [&](const char* question, const char* key, std::string& value, bool secret = false) {
        for (;;) {
            if (!a.ask(question, value, v, secret))
                return false;
            std::string error;
            if (!v.empty() && !validSetting(key, v, error)) {
                out << "     " << error << "\n";
                continue;
            }
            value = v;
            return true;
        }
    };
    if (!askChecked("     Server name", "name", c.name) || !askChecked("     UDP port", "port", c.port) ||
        !askChecked("     Game type (coop, dm, tdm)", "mode", c.mode) ||
        !askChecked("     Password (none = open)", "password", c.password, true))
        return false;

    // Apply, checked as a whole by the caller's next start.
    ServerSettings next = s;
    std::string error;
    for (const auto& [key, value] : setupSettings(c))
        if (!next.set(key, value, error)) {
            out << "     " << key << ": " << error << "\n";
            return false;
        }
    s = next;
    out << "\nSetup done. `DrakanServer --setup` runs it again; every answer is also a setting (`get`, `set`).\n\n";
    return true;
}

} // namespace drakan::server
