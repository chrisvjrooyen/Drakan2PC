#include "hle/ModPack.h"
#include "hle/IsoFs.h"
#include "hle/SaveRecord.h"
#include "hle/Srsc.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include "common/Text.h"

namespace hle::mods {

using drakan::common::asciiLower;
using drakan::common::asciiUpper;
using drakan::common::trim;
namespace fs = std::filesystem;

// ---- small helpers ----------------------------------------------------------------------------------------------
static bool readWhole(const fs::path& p, std::vector<u8>& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}
static bool parseHex64(std::string s, u64& v) {
    s = asciiLower(trim(s));
    if (s.rfind("0x", 0) == 0)
        s = s.substr(2);
    if (s.empty() || s.size() > 16)
        return false;
    v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0)
            return false;
        v = (v << 4) | (u64)d;
    }
    return true;
}

u64 profileHash(const std::string& serial, const std::string& saveId) {
    std::string s = serial + "|" + saveId;
    u64 h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h ? h : 1ull;
}
std::string hex64(u64 v) {
    static const char* d = "0123456789abcdef";
    std::string s(16, '0');
    for (int i = 15; i >= 0; --i, v >>= 4)
        s[(size_t)i] = d[v & 15];
    return s;
}

int compareVersions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& s) {
        std::vector<long> v;
        size_t p = 0;
        while (p <= s.size()) {
            size_t e = s.find('.', p);
            std::string t = s.substr(p, e == std::string::npos ? std::string::npos : e - p);
            v.push_back(std::strtol(t.c_str(), nullptr, 10));
            if (e == std::string::npos)
                break;
            p = e + 1;
        }
        return v;
    };
    auto x = parts(a), y = parts(b);
    size_t n = std::max(x.size(), y.size());
    x.resize(n, 0);
    y.resize(n, 0);
    return x < y ? -1 : x > y ? 1 : 0;
}

// ---- manifest: TOML subset and JSON, both flattened to dotted keys -> list of scalar strings ----------------------
using Flat = std::map<std::string, std::vector<std::string>>;

static bool tomlString(const std::string& s, size_t& p, std::string& out, std::string& err) {
    char q = s[p++];
    out.clear();
    while (p < s.size() && s[p] != q) {
        if (q == '"' && s[p] == '\\' && p + 1 < s.size()) {
            char c = s[++p];
            out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
            ++p;
        } else
            out += s[p++];
    }
    if (p >= s.size()) {
        err = "unterminated string";
        return false;
    }
    ++p;
    return true;
}

// Parses a TOML value text (scalar or array of scalars) into `out`.
static bool tomlValue(const std::string& v, std::vector<std::string>& out, std::string& err) {
    size_t p = 0;
    auto skip = [&] {
        while (p < v.size() && (v[p] == ' ' || v[p] == '\t' || v[p] == '\r' || v[p] == '\n' || v[p] == ','))
            ++p;
    };
    skip();
    if (p >= v.size()) {
        err = "missing value";
        return false;
    }
    bool arr = v[p] == '[';
    if (arr)
        ++p;
    for (;;) {
        skip();
        if (p >= v.size()) {
            if (arr) {
                err = "unterminated array";
                return false;
            }
            return true;
        }
        if (arr && v[p] == ']')
            return true;
        std::string item;
        if (v[p] == '"' || v[p] == '\'') {
            if (!tomlString(v, p, item, err))
                return false;
        } else {
            size_t e = p;
            while (e < v.size() && v[e] != ',' && v[e] != ']' && v[e] != ' ' && v[e] != '\t' && v[e] != '\r' &&
                   v[e] != '\n')
                ++e;
            item = v.substr(p, e - p);
            p = e;
        }
        out.push_back(item);
        if (!arr)
            return true;
    }
}

// Strips a '#' comment that is outside a string.
static std::string tomlStrip(const std::string& l) {
    char q = 0;
    for (size_t i = 0; i < l.size(); ++i) {
        if (q) {
            if (l[i] == '\\' && q == '"')
                ++i;
            else if (l[i] == q)
                q = 0;
        } else if (l[i] == '"' || l[i] == '\'')
            q = l[i];
        else if (l[i] == '#')
            return l.substr(0, i);
    }
    return l;
}
static int bracketDepth(const std::string& l) {
    int d = 0;
    char q = 0;
    for (size_t i = 0; i < l.size(); ++i) {
        if (q) {
            if (l[i] == '\\' && q == '"')
                ++i;
            else if (l[i] == q)
                q = 0;
        } else if (l[i] == '"' || l[i] == '\'')
            q = l[i];
        else if (l[i] == '[')
            ++d;
        else if (l[i] == ']')
            --d;
    }
    return d;
}

static bool parseToml(const std::string& text, Flat& out, std::string& err) {
    std::string table;
    size_t pos = 0;
    int lineNo = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = e == std::string::npos ? text.size() : e + 1;
        ++lineNo;
        line = trim(tomlStrip(line));
        if (line.empty())
            continue;
        if (line[0] == '[') {
            if (line.size() > 1 && line[1] == '[')
                continue; // array of tables: not part of the schema
            size_t close = line.find(']');
            if (close == std::string::npos) {
                err = "line " + std::to_string(lineNo) + ": bad table header";
                return false;
            }
            table = trim(line.substr(1, close - 1));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            err = "line " + std::to_string(lineNo) + ": expected key = value";
            return false;
        }
        std::string key = trim(line.substr(0, eq));
        if (key.size() >= 2 && (key[0] == '"' || key[0] == '\'') && key.back() == key[0])
            key = key.substr(1, key.size() - 2);
        std::string val = line.substr(eq + 1);
        // multi-line arrays
        while (bracketDepth(val) > 0 && pos < text.size()) {
            size_t e2 = text.find('\n', pos);
            std::string more = text.substr(pos, e2 == std::string::npos ? std::string::npos : e2 - pos);
            pos = e2 == std::string::npos ? text.size() : e2 + 1;
            ++lineNo;
            val += "\n" + tomlStrip(more);
        }
        std::vector<std::string> items;
        std::string verr;
        if (!tomlValue(val, items, verr)) {
            err = "line " + std::to_string(lineNo) + ": " + verr;
            return false;
        }
        out[table.empty() ? key : table + "." + key] = items;
    }
    return true;
}

struct JsonParser {
    // Arrays and objects nest at most this deep: a manifest is a mod pack's (from anywhere), and each level is a
    // recursive call (a file of brackets must fail, not overflow the stack).
    static constexpr int kMaxDepth = 32;
    const std::string& s;
    size_t p = 0;
    std::string err;
    Flat& out;
    int depth = 0;
    void ws() {
        while (p < s.size() && isspace((unsigned char)s[p]))
            ++p;
    }
    bool fail(const char* m) {
        if (err.empty())
            err = std::string(m) + " at offset " + std::to_string(p);
        return false;
    }
    bool str(std::string& o) {
        if (p >= s.size() || s[p] != '"')
            return fail("expected string");
        ++p;
        o.clear();
        while (p < s.size() && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < s.size()) {
                char c = s[++p];
                if (c == 'u' && p + 4 < s.size()) {
                    unsigned cp = (unsigned)std::strtoul(s.substr(p + 1, 4).c_str(), nullptr, 16);
                    p += 4;
                    if (cp < 0x80)
                        o += (char)cp;
                    else if (cp < 0x800) {
                        o += (char)(0xC0 | (cp >> 6));
                        o += (char)(0x80 | (cp & 63));
                    } else {
                        o += (char)(0xE0 | (cp >> 12));
                        o += (char)(0x80 | ((cp >> 6) & 63));
                        o += (char)(0x80 | (cp & 63));
                    }
                } else
                    o += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
                ++p;
            } else
                o += s[p++];
        }
        if (p >= s.size())
            return fail("unterminated string");
        ++p;
        return true;
    }
    // sink != null: inside an array, scalars go to the sink and containers are skipped (parsed with an empty prefix
    // into a scratch map). sink == null: object member / top level.
    bool value(const std::string& prefix, std::vector<std::string>* sink) {
        ws();
        if (p >= s.size())
            return fail("unexpected end");
        char c = s[p];
        if ((c == '{' || c == '[') && depth >= kMaxDepth)
            return fail("nested too deep");
        struct Level {
            int& d;
            explicit Level(int& depthRef) : d(++depthRef) {}
            ~Level() { --d; }
        } level(depth);
        if (c == '{') {
            if (sink) { // object inside an array: parse and discard
                Flat scratch;
                JsonParser inner{s, p, {}, scratch, depth};
                if (!inner.value(std::string(), nullptr))
                    return fail(inner.err.c_str());
                p = inner.p;
                return true;
            }
            ++p;
            ws();
            if (p < s.size() && s[p] == '}') {
                ++p;
                return true;
            }
            for (;;) {
                ws();
                std::string k;
                if (!str(k))
                    return false;
                ws();
                if (p >= s.size() || s[p] != ':')
                    return fail("expected ':'");
                ++p;
                if (!value(prefix.empty() ? k : prefix + "." + k, nullptr))
                    return false;
                ws();
                if (p < s.size() && s[p] == ',') {
                    ++p;
                    continue;
                }
                if (p < s.size() && s[p] == '}') {
                    ++p;
                    return true;
                }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++p;
            std::vector<std::string> items;
            ws();
            if (p < s.size() && s[p] == ']') {
                ++p;
                if (!sink)
                    out[prefix] = items;
                return true;
            }
            for (;;) {
                if (!value(prefix, &items))
                    return false;
                ws();
                if (p < s.size() && s[p] == ',') {
                    ++p;
                    continue;
                }
                if (p < s.size() && s[p] == ']') {
                    ++p;
                    break;
                }
                return fail("expected ',' or ']'");
            }
            if (!sink)
                out[prefix] = items;
            return true;
        }
        std::string v;
        if (c == '"') {
            if (!str(v))
                return false;
        } else {
            size_t e = p;
            while (e < s.size() && s[e] != ',' && s[e] != '}' && s[e] != ']' && !isspace((unsigned char)s[e]))
                ++e;
            v = s.substr(p, e - p);
            p = e;
            if (v.empty())
                return fail("bad value");
        }
        if (sink)
            sink->push_back(v);
        else
            out[prefix] = {v};
        return true;
    }
};

static bool validId(const std::string& id) {
    if (id.empty() || id.size() > 64)
        return false;
    for (char c : id)
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'))
            return false;
    return true;
}

bool parseManifest(const std::string& textIn, bool json, Manifest& m, std::string& err) {
    Flat f;
    std::string text = textIn;
    if (text.size() >= 3 && (u8)text[0] == 0xEF && (u8)text[1] == 0xBB && (u8)text[2] == 0xBF)
        text.erase(0, 3); // BOM
    if (json) {
        JsonParser jp{text, 0, {}, f};
        jp.ws();
        if (jp.p >= text.size() || text[jp.p] != '{') {
            err = "mod.json: top level must be an object";
            return false;
        }
        if (!jp.value(std::string(), nullptr)) {
            err = "mod.json: " + jp.err;
            return false;
        }
    } else if (!parseToml(text, f, err)) {
        err = "mod.toml: " + err;
        return false;
    }
    auto one = [&](const char* k) -> std::string {
        auto it = f.find(k);
        return it == f.end() || it->second.empty() ? std::string() : it->second[0];
    };
    auto many = [&](const char* k) {
        auto it = f.find(k);
        return it == f.end() ? std::vector<std::string>() : it->second;
    };
    m = Manifest();
    std::string fmt = one("format");
    m.format = fmt.empty() ? 1 : std::atoi(fmt.c_str());
    m.id = one("id");
    m.name = one("name");
    m.version = one("version");
    m.build = one("build");
    m.saveScope = one("save_scope");
    m.saveRevision = std::max(0, std::atoi(one("save_revision").c_str()));
    m.saveAddedObjects = many("save_added_objects");
    m.saveReplacedEffects = many("save_replaced_effects");
    m.saveRelinkedPowerUps = many("save_relinked_powerups");
    m.saveResetTogglers = many("save_reset_togglers");
    m.saveReclassedObjects = many("save_reclassed_objects");
    m.saveRestoredNpcWeapons = many("save_restored_npc_weapons");
    m.saveRestoredWeaponCharges = many("save_restored_weapon_charges");
    m.author = one("author");
    m.description = one("description");
    m.menuLanguage = one("menu_language");
    m.profiles = many("target.profile");
    m.profileHashes = many("target.hash");
    m.loadAfter = many("load.after");
    m.loadBefore = many("load.before");
    m.dependencies = many("dependencies");
    m.levels = many("levels");
    m.campaign = one("campaign");
    m.campaignName = one("campaign_name");
    m.campaignStart = one("campaign_start");
    m.campaignDescription = one("campaign_description");
    m.campaignSaves = one("campaign_saves");
    m.campaignTitleMusic = one("campaign_title_music");
    m.campaignCreditsMusic = one("campaign_credits_music");
    m.campaignCreditsBackdrop = many("campaign_credits_backdrop");
    m.campaignCreditsLogos = many("campaign_credits_logos");
    const auto switchedOff = [&](const char* key) {
        std::string v = one(key);
        for (char& ch : v)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return v == "false" || v == "0" || v == "no" || v == "off";
    };
    m.campaignSpells = !switchedOff("campaign_spells");
    m.campaignTreasure = !switchedOff("campaign_treasure");
    m.campaignGoldCounter = !switchedOff("campaign_gold_counter");
    m.levelCopies = many("level_copies");
    m.levelAspect = many("level_aspect");
    m.oneWayExits = many("one_way_exits");
    for (auto& d : many("load.dependencies")) // tolerated: written after a [load] header by mistake
        m.dependencies.push_back(d);
    if (!validId(m.id)) {
        err = "'id' is missing or invalid (use 1-64 of letters, digits, '.', '_', '-')";
        return false;
    }
    if (!m.build.empty() && !validId(m.build)) {
        err = "'build' is invalid (use 1-64 of letters, digits, '.', '_', '-')";
        return false;
    }
    if (m.name.empty())
        m.name = m.id;
    if (m.version.empty())
        m.version = "0";
    return true;
}

// ---- archives -----------------------------------------------------------------------------------------------------
static bool safeRelPath(const std::string& p) {
    if (p.empty() || p[0] == '/' || p.find(':') != std::string::npos)
        return false;
    size_t s = 0;
    while (s <= p.size()) {
        size_t e = p.find('/', s);
        std::string seg = p.substr(s, e == std::string::npos ? std::string::npos : e - s);
        if (seg == "..")
            return false;
        if (e == std::string::npos)
            break;
        s = e + 1;
    }
    return true;
}

static u32 rd16(const u8* p) {
    return (u32)p[0] | ((u32)p[1] << 8);
}
static u32 rd32(const u8* p) {
    return rd16(p) | (rd16(p + 2) << 16);
}

namespace {
class FolderArchive final : public ModArchive {
public:
    explicit FolderArchive(fs::path root) : root_(std::move(root)) {}
    std::vector<Item> list() const override {
        std::vector<Item> v;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec))
                continue;
            Item i;
            try {
                i.path = fs::relative(it->path(), root_, ec).generic_string();
            } catch (const std::system_error&) {
                continue; // no ANSI form of the name (MSVC throws): read() could not open it by a narrow path either
            }
            i.size = (u64)it->file_size(ec);
            v.push_back(i);
        }
        return v;
    }
    bool read(const std::string& path, std::vector<u8>& out) const override {
        return safeRelPath(path) && readWhole(root_ / path, out);
    }
    std::string describe() const override { return "folder " + root_.string(); }

private:
    fs::path root_;
};

// CRC-32 of a zip member, eight bytes per step (slicing by 8): every member of a pack is checked when it is read.
u32 crc32(const u8* d, size_t n) {
    static u32 table[8][256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (u32 i = 0; i < 256; ++i) {
            u32 c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[0][i] = c;
        }
        for (int k = 1; k < 8; ++k)
            for (u32 i = 0; i < 256; ++i)
                table[k][i] = (table[k - 1][i] >> 8) ^ table[0][table[k - 1][i] & 255];
    });
    u32 c = 0xFFFFFFFFu;
    for (; n >= 8; d += 8, n -= 8) {
        const u32 a = rd32(d) ^ c, b = rd32(d + 4);
        c = table[7][a & 255] ^ table[6][(a >> 8) & 255] ^ table[5][(a >> 16) & 255] ^ table[4][a >> 24] ^
            table[3][b & 255] ^ table[2][(b >> 8) & 255] ^ table[1][(b >> 16) & 255] ^ table[0][b >> 24];
    }
    for (size_t i = 0; i < n; ++i)
        c = table[0][(c ^ d[i]) & 255] ^ (c >> 8);
    return ~c;
}

class ZipArchive final : public ModArchive {
    static constexpr u32 kMaxZipMember = 1u << 30; // far above any disc file; rejects a corrupt usize

public:
    struct Ent {
        std::string path;
        u32 method, crc, csize, usize, lho;
    };
    bool open(const std::string& path, std::string& err) {
        path_ = path;
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) {
            err = "cannot open " + path;
            return false;
        }
        std::streamoff size = in.tellg();
        if (size < 22) {
            err = "not a zip (too small)";
            return false;
        }
        size_t tail = (size_t)std::min<std::streamoff>(size, 22 + 65535);
        std::vector<u8> t(tail);
        in.seekg(size - (std::streamoff)tail);
        in.read((char*)t.data(), (std::streamsize)tail);
        size_t eocd = std::string::npos;
        for (size_t i = tail - 22 + 1; i-- > 0;)
            if (rd32(&t[i]) == 0x06054b50u) {
                eocd = i;
                break;
            }
        if (eocd == std::string::npos) {
            err = "not a zip (no end-of-central-directory record)";
            return false;
        }
        u32 count = rd16(&t[eocd + 10]), cdSize = rd32(&t[eocd + 12]), cdOff = rd32(&t[eocd + 16]);
        if (count == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) {
            err = "zip64 archives are not supported";
            return false;
        }
        if ((u64)cdOff + cdSize > (u64)size) {
            err = "corrupt zip (central directory out of range)";
            return false;
        }
        std::vector<u8> cd(cdSize);
        in.seekg(cdOff);
        in.read((char*)cd.data(), cdSize);
        size_t p = 0;
        for (u32 i = 0; i < count; ++i) {
            if (p + 46 > cd.size() || rd32(&cd[p]) != 0x02014b50u) {
                err = "corrupt zip (bad central directory entry)";
                return false;
            }
            u32 flags = rd16(&cd[p + 8]), nlen = rd16(&cd[p + 28]), elen = rd16(&cd[p + 30]), clen = rd16(&cd[p + 32]);
            if (p + 46 + nlen + elen + clen > cd.size()) {
                err = "corrupt zip (entry overruns directory)";
                return false;
            }
            Ent e;
            e.method = rd16(&cd[p + 10]);
            e.crc = rd32(&cd[p + 16]);
            e.csize = rd32(&cd[p + 20]);
            e.usize = rd32(&cd[p + 24]);
            e.lho = rd32(&cd[p + 42]);
            e.path.assign((const char*)&cd[p + 46], nlen);
            std::replace(e.path.begin(), e.path.end(), '\\', '/');
            p += 46 + nlen + elen + clen;
            if (e.path.empty() || e.path.back() == '/')
                continue; // directory
            if (flags & 1) {
                err = "encrypted zip entries are not supported (" + e.path + ")";
                return false;
            }
            if (e.csize == 0xFFFFFFFFu || e.usize == 0xFFFFFFFFu) {
                err = "zip64 entries are not supported (" + e.path + ")";
                return false;
            }
            // read() allocates csize bytes before reading and inflates up to usize, so a corrupt directory must not
            // name more data than the archive holds or an absurd inflated size.
            if ((u64)e.lho + 30 + e.csize > (u64)size || e.usize > kMaxZipMember) {
                err = "corrupt zip (entry out of range: " + e.path + ")";
                return false;
            }
            if (!safeRelPath(e.path))
                continue;                         // never reachable through read(): dropped (zip-slip)
            index_.emplace(e.path, ents_.size()); // the first member of a name wins, as a scan from the start would
            ents_.push_back(e);
        }
        return true;
    }
    std::vector<Item> list() const override {
        // Only the member read() returns for each name: a later duplicate must not show a size (a small one that a
        // size check trusts) other than what is read.
        std::vector<Item> v;
        for (size_t i = 0; i < ents_.size(); ++i)
            if (index_.at(ents_[i].path) == i)
                v.push_back({ents_[i].path, ents_[i].usize, ents_[i].crc, true});
        return v;
    }
    // Safe from several threads at once: only taking and returning a file stream is locked, the member is read,
    // inflated and checked outside the lock (ModManager::installFiles reads a pack's members in parallel).
    bool read(const std::string& path, std::vector<u8>& out) const override {
        const auto found = index_.find(path);
        if (found == index_.end())
            return false;
        const Ent& e = ents_[found->second];
        std::vector<u8> c(e.csize);
        {
            std::unique_ptr<std::ifstream> in = takeStream();
            if (!in)
                return false;
            u8 h[30];
            in->seekg(e.lho);
            in->read((char*)h, 30);
            bool ok = *in && rd32(h) == 0x04034b50u;
            if (ok) {
                in->seekg((std::streamoff)e.lho + 30 + rd16(h + 26) + rd16(h + 28));
                in->read((char*)c.data(), e.csize);
                ok = static_cast<bool>(*in);
            }
            if (!ok)
                return false; // the stream is dropped: its error state is not reused
            std::lock_guard<std::mutex> lk(mu_);
            if (hold_)
                streams_.push_back(std::move(in));
        }
        if (e.method == 0) {
            if (e.csize != e.usize)
                return false;
            out = std::move(c);
        } else if (e.method == 8) {
            if (!inflateRaw(c.data(), c.size(), out, e.usize))
                return false;
        } else
            return false;
        return out.size() == e.usize && crc32(out.data(), out.size()) == e.crc;
    }
    std::string describe() const override { return "zip " + path_; }
    void holdOpen(bool hold) const override {
        std::lock_guard<std::mutex> lk(mu_);
        hold_ = hold;
        if (!hold)
            streams_.clear();
    }

private:
    // An open stream on the archive: one that an earlier read returned while holdOpen is on, else a new one (one per
    // concurrent reader). Opening the file for every member cost more than reading the small members of a large pack.
    std::unique_ptr<std::ifstream> takeStream() const {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!streams_.empty()) {
                std::unique_ptr<std::ifstream> s = std::move(streams_.back());
                streams_.pop_back();
                return s;
            }
        }
        auto s = std::make_unique<std::ifstream>(path_, std::ios::binary);
        return *s ? std::move(s) : nullptr;
    }
    std::string path_;
    std::vector<Ent> ents_;
    std::unordered_map<std::string, size_t> index_; // member path -> ents_ index
    mutable std::mutex mu_;
    mutable bool hold_ = false;
    mutable std::vector<std::unique_ptr<std::ifstream>> streams_;
};
} // namespace

std::shared_ptr<ModArchive> openArchive(const std::string& path, std::string& err) {
    std::error_code ec;
    if (fs::is_directory(path, ec))
        return std::make_shared<FolderArchive>(path);
    if (fs::is_regular_file(path, ec)) {
        auto z = std::make_shared<ZipArchive>();
        if (!z->open(path, err))
            return nullptr;
        return z;
    }
    err = "no such folder or zip: " + path;
    return nullptr;
}

// ---- inflate (RFC 1951) -------------------------------------------------------------------------------------------
// Table driven: a 64 bit bit buffer and one lookup of kRootBits bits per symbol (canonical codes, bit reversed); the
// bit by bit canonical walk (as in the puff reference decoder of zlib) remains for the rare longer codes. A large pack
// holds hundreds of megabytes of deflate data that is read at start-up, so the speed matters
// (docs/journal/2026-11-12/perf-loading-hitches.md).
namespace {
struct Inflater {
    const u8* in;
    size_t n, pos = 0;
    u64 buf = 0;
    int cnt = 0;
    std::vector<u8>& out; // sized ahead of the data while running; `outLen` bytes of it are written
    size_t limit;
    size_t outLen = 0;
    bool bad = false;
    static constexpr int kRootBits = 10;
    struct Huff {
        u16 count[16];
        u16 symbol[288];
        u16 root[1 << kRootBits]; // (symbol << 4) | code length; 0 = a longer code (or none)
    };
    void refill() {
        while (cnt <= 56 && pos < n) {
            buf |= (u64)in[pos++] << cnt;
            cnt += 8;
        }
    }
    int bits(int need) { // need <= 16
        if (cnt < need) {
            refill();
            if (cnt < need) {
                bad = true;
                return 0;
            }
        }
        const int v = (int)(buf & ((1u << need) - 1));
        buf >>= need;
        cnt -= need;
        return v;
    }
    // Room for `total` output bytes (total <= limit, checked by the caller).
    void room(size_t total) {
        if (total > out.size())
            out.resize(std::min(limit, std::max({total, out.size() * 2, (size_t)4096})));
    }
    static int construct(Huff& h, const u16* len, int num) {
        for (int i = 0; i < 16; ++i)
            h.count[i] = 0;
        for (int i = 0; i < num; ++i)
            h.count[len[i]]++;
        memset(h.root, 0, sizeof h.root);
        if (h.count[0] == num)
            return 0;
        int left = 1;
        for (int i = 1; i < 16; ++i) {
            left <<= 1;
            left -= h.count[i];
            if (left < 0)
                return left;
        }
        u16 offs[16];
        offs[1] = 0;
        for (int i = 1; i < 15; ++i)
            offs[i + 1] = (u16)(offs[i] + h.count[i]);
        for (int i = 0; i < num; ++i)
            if (len[i])
                h.symbol[offs[len[i]]++] = (u16)i;
        // Root table: the canonical code of every symbol up to kRootBits long, bit reversed (deflate sends a code's
        // most significant bit first, the bit buffer holds the first bit lowest), at every index that starts with it.
        u32 code = 0;
        int index = 0;
        for (int l = 1; l <= kRootBits; ++l) {
            for (int k = 0; k < h.count[l]; ++k, ++code, ++index) {
                u32 rev = 0;
                for (int b = 0; b < l; ++b)
                    rev |= ((code >> b) & 1u) << (l - 1 - b);
                const u16 entry = (u16)((h.symbol[index] << 4) | l);
                for (u32 x = rev; x < (1u << kRootBits); x += 1u << l)
                    h.root[x] = entry;
            }
            code <<= 1;
        }
        return left;
    }
    int decode(const Huff& h) {
        if (cnt < 15)
            refill();
        if (const u16 e = h.root[buf & ((1u << kRootBits) - 1)]) {
            const int l = e & 15;
            if (l > cnt) {
                bad = true; // the code runs past the end of the input
                return -1;
            }
            buf >>= l;
            cnt -= l;
            return e >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; ++len) {
            if (len > cnt) {
                bad = true;
                return -1;
            }
            code |= (int)((buf >> (len - 1)) & 1);
            int count = h.count[len];
            if (code - count < first) {
                buf >>= len;
                cnt -= len;
                return h.symbol[index + (code - first)];
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
    bool codes(const Huff& lc, const Huff& dc) {
        static const u16 lens[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                     31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const u16 lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                     2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const u16 dists[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                      33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                      1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const u16 dext[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                     6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = decode(lc);
            if (sym < 0 || bad)
                return false;
            if (sym < 256) {
                if (outLen >= limit)
                    return false;
                room(outLen + 1);
                out[outLen++] = (u8)sym;
            } else if (sym == 256)
                return true;
            else {
                sym -= 257;
                if (sym >= 29)
                    return false;
                const size_t len = (size_t)lens[sym] + (size_t)bits(lext[sym]);
                int ds = decode(dc);
                if (ds < 0 || ds >= 30 || bad)
                    return false;
                size_t dist = (size_t)dists[ds] + (size_t)bits(dext[ds]);
                if (bad || dist > outLen || outLen + len > limit)
                    return false;
                room(outLen + len);
                u8* to = out.data() + outLen;
                const u8* from = to - dist;
                if (dist >= len)
                    memcpy(to, from, len);
                else
                    for (size_t i = 0; i < len; ++i) // overlapping: the copy repeats what it has just written
                        to[i] = from[i];
                outLen += len;
            }
        }
    }
    bool run() {
        int last;
        do {
            last = bits(1);
            int type = bits(2);
            if (bad)
                return false;
            if (type == 0) {
                // Stored: continues at the next byte boundary. The bit buffer holds the rest of the current byte and
                // whole bytes read ahead; the first is dropped, the others go back to the input.
                cnt -= cnt & 7;
                pos -= (size_t)(cnt / 8);
                buf = 0;
                cnt = 0;
                if (pos + 4 > n)
                    return false;
                u32 len = rd16(in + pos), nlen = rd16(in + pos + 2);
                pos += 4;
                if (len != (~nlen & 0xFFFF) || pos + len > n || outLen + len > limit)
                    return false;
                room(outLen + len);
                if (len)
                    memcpy(out.data() + outLen, in + pos, len);
                outLen += len;
                pos += len;
            } else if (type == 1) {
                Huff lc, dc;
                u16 l[288];
                int s = 0;
                for (; s < 144; ++s)
                    l[s] = 8;
                for (; s < 256; ++s)
                    l[s] = 9;
                for (; s < 280; ++s)
                    l[s] = 7;
                for (; s < 288; ++s)
                    l[s] = 8;
                construct(lc, l, 288);
                for (s = 0; s < 30; ++s)
                    l[s] = 5;
                construct(dc, l, 30);
                if (!codes(lc, dc))
                    return false;
            } else if (type == 2) {
                static const u16 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
                if (bad || nlen > 286 || ndist > 30)
                    return false;
                u16 lengths[320] = {};
                for (int i = 0; i < ncode; ++i)
                    lengths[order[i]] = (u16)bits(3);
                Huff lencode;
                if (construct(lencode, lengths, 19) != 0)
                    return false;
                int idx = 0;
                while (idx < nlen + ndist) {
                    int sym = decode(lencode);
                    if (sym < 0 || bad)
                        return false;
                    if (sym < 16)
                        lengths[idx++] = (u16)sym;
                    else {
                        int len = 0, rep;
                        if (sym == 16) {
                            if (idx == 0)
                                return false;
                            len = lengths[idx - 1];
                            rep = 3 + bits(2);
                        } else if (sym == 17)
                            rep = 3 + bits(3);
                        else
                            rep = 11 + bits(7);
                        if (idx + rep > nlen + ndist)
                            return false;
                        while (rep--)
                            lengths[idx++] = (u16)len;
                    }
                }
                if (bad || lengths[256] == 0)
                    return false;
                Huff lc, dc;
                int e1 = construct(lc, lengths, nlen);
                if (e1 < 0 || (e1 > 0 && nlen - lc.count[0] != 1))
                    return false;
                int e2 = construct(dc, lengths + nlen, ndist);
                if (e2 < 0 || (e2 > 0 && ndist - dc.count[0] != 1))
                    return false;
                if (!codes(lc, dc))
                    return false;
            } else
                return false;
        } while (!last);
        return true;
    }
};
} // namespace

bool inflateRaw(const u8* in, size_t inSize, std::vector<u8>& out, size_t expectedSize) {
    out.clear();
    // `expectedSize` is the most the stream may produce (a zip member's exact size, or a generous cap): start with what
    // the input plausibly inflates to and grow to the cap only when the data asks for it.
    out.resize(std::min(expectedSize, inSize * 8 + 4096));
    Inflater z{in, inSize, 0, 0, 0, out, expectedSize};
    const bool ok = z.run();
    out.resize(z.outLen);
    return ok;
}

// ---- merged entry replacements ------------------------------------------------------------------------------------
class ModOverride final : public IResourceOverride {
public:
    struct Key {
        std::string file;
        u16 type, id, sub;
        bool operator<(const Key& o) const {
            return std::tie(file, type, id, sub) < std::tie(o.file, o.type, o.id, o.sub);
        }
    };
    struct Src {
        std::shared_ptr<ModArchive> archive;
        std::string path;
        size_t modIndex;
        std::string modId;
        u64 size;
        std::shared_ptr<const GlyphMap> fontGlyphs;
    };
    std::map<Key, Src> map;
    ModLimits limits;

    const Src* find(const ResourceId& id) const {
        auto a = map.find(Key{id.file, id.type, id.id, id.sub});
        auto b = map.find(Key{id.file, id.type, id.id, 0xFFFF});
        if (a == map.end() && b == map.end())
            return nullptr;
        if (a == map.end())
            return &b->second;
        if (b == map.end())
            return &a->second;
        return a->second.modIndex >= b->second.modIndex ? &a->second : &b->second; // later mod wins
    }
    bool wants(const ResourceId& id) override { return find(id) != nullptr; }
    bool apply(const ResourceId& id, std::vector<u8>& data) override {
        const Src* s = find(id);
        if (!s)
            return false;
        std::vector<u8> b;
        if (!s->archive->read(s->path, b) || b.empty()) {
            logf("mods: %s: cannot read %s, original entry kept", s->modId.c_str(), s->path.c_str());
            return false;
        }
        const size_t orig = data.size();
        if (b.size() > limits.maxWholeEntry && orig <= limits.maxWholeEntry) {
            logf("mods: %s: %s %04x/%u/%u would grow from %zu to %zu bytes, past the %u byte whole-entry limit of the "
                 "resource loader; original entry kept",
                 s->modId.c_str(), id.file.c_str(), id.type, id.id, id.sub, orig, b.size(), limits.maxWholeEntry);
            return false;
        }
        if (b.size() > orig)
            logf("mods: %s: %s %04x/%u/%u grows %zu -> %zu bytes (guest buffer sizes unverified)", s->modId.c_str(),
                 id.file.c_str(), id.type, id.id, id.sub, orig, b.size());
        data = std::move(b);
        return true;
    }
};

// ---- SRSC patching ------------------------------------------------------------------------------------------------
bool NewEntryKey::operator<(const NewEntryKey& o) const {
    return std::tie(file, type, id, sub) < std::tie(o.file, o.type, o.id, o.sub);
}

namespace {
struct OdbCounts {
    size_t classes = 0, groups = 0;
};
size_t countType(const std::vector<SrscEntry>& ents, u16 type) {
    size_t n = 0;
    for (const SrscEntry& e : ents)
        n += e.type == type;
    return n;
}
bool patchesTouchCounts(const OdbCounts& before, const std::vector<SrscEntry>& after) {
    return before.classes != countType(after, 0x102) || before.groups != countType(after, 0x101);
}

// ODB 0x0103 = zlib stream of the field-definition lists, one per 0x0102 record in record order: u32 count, then per
// field u32 type, u16 length, name. Start offsets of each list in `blob` (plus the end); false unless it parses
// exactly.
bool fieldListOffsets(const std::vector<u8>& blob, std::vector<size_t>& at) {
    at.clear();
    size_t o = 0;
    while (o < blob.size()) {
        at.push_back(o);
        if (blob.size() - o < 4)
            return false;
        const u32 n = rd32(&blob[o]);
        o += 4;
        for (u32 i = 0; i < n; ++i) {
            if (blob.size() - o < 6)
                return false;
            const size_t len = rd16(&blob[o + 4]);
            if (blob.size() - o - 6 < len)
                return false;
            o += 6 + len;
        }
    }
    at.push_back(o);
    return true;
}
} // namespace

bool unzlib(const u8* p, size_t n, std::vector<u8>& out) {
    return n > 6 && (p[0] & 0x0F) == 8 && ((p[0] << 8) | p[1]) % 31 == 0 && inflateRaw(p + 2, n - 2, out, 64u << 20);
}

// zlib stream of stored blocks (no compression; any inflater reads it).
std::vector<u8> zlibStored(const std::vector<u8>& d) {
    std::vector<u8> z = {0x78, 0x01};
    size_t o = 0;
    do {
        const size_t len = std::min<size_t>(d.size() - o, 0xFFFF);
        z.push_back(o + len == d.size() ? 1 : 0);
        z.push_back((u8)len);
        z.push_back((u8)(len >> 8));
        z.push_back((u8)~len);
        z.push_back((u8)(~len >> 8));
        z.insert(z.end(), d.begin() + (std::ptrdiff_t)o, d.begin() + (std::ptrdiff_t)(o + len));
        o += len;
    } while (o < d.size());
    u32 a = 1, b = 0;
    for (u8 c : d) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    const u32 adler = (b << 16) | a;
    for (int s = 24; s >= 0; s -= 8)
        z.push_back((u8)(adler >> s));
    return z;
}

bool rebaseFieldLists(const std::vector<u8>& baseStored, size_t baseClasses, size_t newClasses,
                      std::vector<u8>& packStored) {
    std::vector<u8> base, pack;
    std::vector<size_t> baseAt, packAt;
    if (!unzlib(baseStored.data(), baseStored.size(), base) || !fieldListOffsets(base, baseAt) ||
        !unzlib(packStored.data(), packStored.size(), pack) || !fieldListOffsets(pack, packAt))
        return false;
    const size_t baseLists = baseAt.size() - 1, packLists = packAt.size() - 1;
    if (baseLists != baseClasses || packLists < newClasses || packLists == baseClasses + newClasses)
        return false; // not an ODB whose lists pair with its records, or the pack already fits this container
    std::vector<u8> merged = base;
    merged.insert(merged.end(), pack.begin() + (std::ptrdiff_t)packAt[packLists - newClasses], pack.end());
    packStored = zlibStored(merged);
    return true;
}

bool patchSrsc(const std::vector<u8>& in, const std::vector<SrscPatch>& patches, std::vector<u8>& out,
               std::string& err) {
    if (in.size() < 16 || memcmp(in.data(), "SRSC", 4) != 0) {
        err = "not an SRSC container";
        return false;
    }
    const u32 idx = rd32(&in[6]), cnt = rd32(&in[10]);
    if (idx < 16 || idx > in.size() || (u64)cnt * 14 > in.size() - idx) {
        err = "SRSC index out of range";
        return false;
    }
    std::vector<SrscEntry> ents(cnt);
    for (u32 i = 0; i < cnt; ++i) {
        const u8* q = &in[(size_t)idx + (size_t)i * 14];
        SrscEntry& e = ents[i];
        e.type = (u16)rd16(q);
        e.id = (u16)rd16(q + 2);
        e.sub = (u16)rd16(q + 4);
        e.off = rd32(q + 6);
        e.size = rd32(q + 10);
        if ((u64)e.off + e.size > idx) {
            err = "SRSC entry outside the data region";
            return false;
        }
    }
    OdbCounts origCounts;
    origCounts.classes = countType(ents, 0x102);
    origCounts.groups = countType(ents, 0x101);
    out.assign(in.begin(), in.begin() + idx);
    auto append = [&](const std::vector<u8>& d) {
        while (out.size() % 8)
            out.push_back(0);
        const u32 o = (u32)out.size();
        out.insert(out.end(), d.begin(), d.end());
        return o;
    };
    auto shared = [&](size_t self) {
        const SrscEntry& a = ents[self];
        for (size_t j = 0; j < ents.size(); ++j) {
            if (j == self || ents[j].size == 0 || a.size == 0)
                continue;
            if (ents[j].off < (u64)a.off + a.size && a.off < (u64)ents[j].off + ents[j].size)
                return true;
        }
        return false;
    };
    // A pack's field-list override (0x0103) is the lists of the container it was built against plus one list per record
    // it adds. The language trees of the disc differ in their own class records (the German Level 1 - Common has 4
    // fewer, the Italian 3 more than the English one the converter reads), so on another tree the pack's lists would
    // pair with the wrong records. There the container keeps its own lists and gets the pack's last lists (those of the
    // added records) appended.
    std::vector<SrscPatch> rebased;
    const std::vector<SrscPatch>* use = &patches;
    {
        size_t added = 0;
        for (const SrscPatch& p : patches) {
            if (!p.add || p.type != 0x102)
                continue;
            bool exists = false;
            for (const SrscEntry& e : ents)
                exists = exists || (e.type == p.type && e.id == p.id && e.sub == p.sub);
            added += !exists;
        }
        for (size_t i = 0; i < patches.size() && added; ++i) {
            if (patches[i].type != 0x103 || patches[i].add)
                continue;
            for (const SrscEntry& e : ents) {
                if (e.type != 0x103 || e.id != patches[i].id || (patches[i].sub != 0xFFFF && e.sub != patches[i].sub))
                    continue;
                std::vector<u8> own(in.begin() + e.off, in.begin() + e.off + e.size), lists = patches[i].data;
                if (rebaseFieldLists(own, origCounts.classes, added, lists)) {
                    rebased = patches;
                    rebased[i].data = std::move(lists);
                    use = &rebased;
                    logf("mods: field lists of an ODB with %zu own classes kept, the pack's %zu new lists appended",
                         origCounts.classes, added);
                }
                break;
            }
        }
    }
    // Entries by (type, id), in index order: a pack with thousands of patches for a container of thousands of entries
    // (the animation databases) made the plain scan per patch a visible part of start-up.
    std::unordered_map<u32, std::vector<u32>> byTypeId;
    for (size_t i = 0; i < ents.size(); ++i)
        byTypeId[((u32)ents[i].type << 16) | ents[i].id].push_back((u32)i);
    {
        size_t extra = ents.size() * 14 + 64;
        for (const SrscPatch& p : *use)
            extra += p.data.size() + 8;
        out.reserve(out.size() + extra);
    }
    for (const SrscPatch& p : *use) {
        if (p.data.size() > 0xFFFFFFF0u) {
            err = "entry too large";
            return false;
        }
        bool hit = false;
        const u32 typeId = ((u32)p.type << 16) | p.id;
        const auto same = byTypeId.find(typeId);
        for (size_t at = 0; same != byTypeId.end() && at < same->second.size(); ++at) {
            const size_t i = same->second[at];
            SrscEntry& e = ents[i];
            const bool subOk = (p.sub == 0xFFFF && !p.add) || e.sub == p.sub;
            if (!subOk)
                continue;
            hit = true;
            if (p.data.size() <= e.size && !shared(i)) {
                if (!p.data.empty())
                    memcpy(&out[e.off], p.data.data(), p.data.size());
                e.size = (u32)p.data.size();
            } else {
                e.off = append(p.data);
                e.size = (u32)p.data.size();
            }
        }
        if (!hit) {
            if (p.add) {
                if (p.sub == 0xFFFF) {
                    err = "a new entry needs an exact sub id";
                    return false;
                }
                SrscEntry e{p.type, p.id, p.sub, append(p.data), (u32)p.data.size()};
                byTypeId[typeId].push_back((u32)ents.size());
                ents.push_back(e);
            } else
                logf("mods: patch for %04x/%u/%d matches no entry, skipped", p.type, p.id, (s16)p.sub);
        }
    }
    // ODB container header record 0x0100 (id 0, sub 0): u16 class count (0x0102 records), u16 group count (0x0101
    // records), then the library path. The guest sizes its per-ODB class and group tables from these two counts and
    // fills them from the index; records beyond the declared counts overflow the tables (2 extra records fit in the
    // allocator's slack, 3 or more corrupt the heap: the level never finishes loading). Keep the counts in step with
    // the index when records were added or removed, unless the pack set them itself (then they differ from the
    // original counts and stay as written).
    if (patchesTouchCounts(origCounts, ents)) {
        for (SrscEntry& e : ents) {
            if (e.type != 0x100 || e.id != 0 || e.sub != 0 || e.size < 4 || (u64)e.off + e.size > out.size())
                continue;
            std::vector<u8> hdr(out.begin() + e.off, out.begin() + e.off + e.size);
            const u32 c = rd16(&hdr[0]), g = rd16(&hdr[2]);
            if (c != origCounts.classes || g != origCounts.groups)
                break; // not the counts we expect (not an ODB, or the pack wrote its own)
            const u16 nc = (u16)std::min<size_t>(countType(ents, 0x102), 0xFFFF);
            const u16 ng = (u16)std::min<size_t>(countType(ents, 0x101), 0xFFFF);
            memcpy(&hdr[0], &nc, 2);
            memcpy(&hdr[2], &ng, 2);
            e.off = append(hdr);
            e.size = (u32)hdr.size();
            logf("mods: ODB header counts updated: %u -> %u classes, %u -> %u groups", c, nc, g, ng);
            break;
        }
    }
    while (out.size() % 8)
        out.push_back(0);
    const u32 newIdx = (u32)out.size();
    out.resize(out.size() + ents.size() * 14);
    for (size_t i = 0; i < ents.size(); ++i) {
        u8* q = &out[newIdx + i * 14];
        memcpy(q, &ents[i].type, 2);
        memcpy(q + 2, &ents[i].id, 2);
        memcpy(q + 4, &ents[i].sub, 2);
        memcpy(q + 6, &ents[i].off, 4);
        memcpy(q + 10, &ents[i].size, 4);
    }
    // header: keep version and pad, update index offset and count
    memcpy(out.data(), in.data(), 6);
    memcpy(out.data() + 6, &newIdx, 4);
    const u32 n = (u32)ents.size();
    memcpy(out.data() + 10, &n, 4);
    memcpy(out.data() + 14, in.data() + 14, 2);
    if (out.capacity() - out.size() > out.size() / 16)
        out.shrink_to_fit(); // the result is kept for the session: do not keep the reserve of in-place patches with it
    return true;
}

// ---- manager ------------------------------------------------------------------------------------------------------
ModManager::ModManager(DiscProfile profile, ModLimits limits)
    : profile_(std::move(profile)), limits_(limits), merged_(std::make_shared<ModOverride>()),
      texts_(std::make_shared<XdbTextOverride>()), subtitles_(std::make_shared<SdbSubtitleOverride>()) {
    merged_->limits = limits_;
}
ModManager::~ModManager() = default;

size_t ModManager::entryCount() const {
    return merged_->map.size();
}
std::shared_ptr<IResourceOverride> ModManager::entries() const {
    return merged_->map.empty() ? nullptr : merged_;
}

static std::string keyStr(const ModOverride::Key& k) {
    char b[64];
    std::snprintf(b, sizeof b, " %04x/%u/", k.type, k.id);
    return k.file + b + (k.sub == 0xFFFF ? std::string("x") : std::to_string(k.sub));
}

static bool readManifestFrom(const ModArchive& a, Manifest& m, std::string& prefix, std::string& err) {
    std::string found;
    bool json = false;
    for (auto& it : a.list()) {
        std::string l = asciiLower(it.path);
        for (const char* n : {"mod.toml", "mod.json"}) {
            std::string nm = n;
            bool root = l == nm;
            bool one = l.size() > nm.size() + 1 && l.compare(l.size() - nm.size(), nm.size(), nm) == 0 &&
                       l[l.size() - nm.size() - 1] == '/' && l.find('/') == l.size() - nm.size() - 1;
            if ((root || one) && (found.empty() || (root && found.find('/') != std::string::npos))) {
                found = it.path;
                json = nm == "mod.json";
            }
        }
    }
    if (found.empty()) {
        err = "no mod.toml or mod.json";
        return false;
    }
    std::vector<u8> b;
    if (!a.read(found, b)) {
        err = "cannot read " + found;
        return false;
    }
    size_t sl = found.rfind('/');
    prefix = sl == std::string::npos ? std::string() : found.substr(0, sl + 1);
    return parseManifest(std::string(b.begin(), b.end()), json, m, err);
}

// The pack key of a mods-folder entry: false (entry skipped) when the name has no ANSI form, as path::string() throws
// std::system_error on MSVC for one.
static bool stemOf(const fs::path& p, std::string& out) {
    std::error_code ec;
    try {
        out = fs::is_directory(p, ec) ? p.filename().string() : p.stem().string();
        return true;
    } catch (const std::system_error&) {
        return false;
    }
}
// Lower-cased extension of a mods-folder entry, empty when it has no ANSI form.
static std::string lowerExt(const fs::path& p) {
    try {
        return asciiLower(p.extension().string());
    } catch (const std::system_error&) {
        return {};
    }
}

size_t ModManager::load(const std::string& modsDir) {
    std::error_code ec;
    std::vector<std::pair<std::string, bool>> order;
    const fs::path iniPath = fs::path(modsDir) / "mods.ini";
    std::set<std::string> listed, unseen; // unseen: lower-case keys the player has not decided on yet (`= new`)
    {
        std::ifstream in(iniPath);
        std::string line;
        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
                continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = trim(line.substr(0, eq)), v = asciiLower(trim(line.substr(eq + 1)));
            if (k.empty() || !listed.insert(asciiLower(k)).second)
                continue;
            if (v == "new")
                unseen.insert(asciiLower(k));
            order.emplace_back(k, v == "on" || v == "1" || v == "true" || v == "yes");
        }
    }
    // new packs on disk: appended as "new" (off until the player enables them: title notice, Mods menu or the file)
    std::vector<std::string> fresh;
    if (fs::is_directory(modsDir, ec)) {
        std::vector<std::string> names;
        // Explicit increment(ec): a range-for increments with the throwing operator++.
        for (fs::directory_iterator e(modsDir, ec), end; !ec && e != end; e.increment(ec)) {
            std::error_code sec; // a failed stat skips the entry, not the rest of the scan
            bool zip = e->is_regular_file(sec) && lowerExt(e->path()) == ".zip";
            std::string stem;
            if ((e->is_directory(sec) || zip) && stemOf(e->path(), stem))
                names.push_back(stem);
        }
        std::sort(names.begin(), names.end());
        // A `new` line whose pack is gone again: the player never decided on it, so there is nothing to remember.
        // It is dropped from mods.ini (and from the list) instead of staying as a missing pack. `on` / `off` lines
        // are decisions and stay (a missing `on` pack is named on the title screen, docs/reference/modding.md).
        std::set<std::string> onDisk, stale;
        for (auto& n : names)
            onDisk.insert(asciiLower(n));
        for (auto& k : unseen)
            if (!onDisk.count(k))
                stale.insert(k);
        if (!stale.empty()) {
            std::vector<std::string> keep;
            {
                std::ifstream in(iniPath);
                std::string raw;
                while (std::getline(in, raw)) {
                    const std::string line = trim(raw);
                    const size_t eq = line.find('=');
                    if (!line.empty() && line[0] != ';' && line[0] != '#' && line[0] != '[' &&
                        eq != std::string::npos && asciiLower(trim(line.substr(eq + 1))) == "new" &&
                        stale.count(asciiLower(trim(line.substr(0, eq)))))
                        continue;
                    keep.push_back(raw);
                }
            }
            const fs::path tmp = iniPath.string() + ".tmp";
            bool written = false;
            {
                std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
                for (auto& l : keep)
                    o << l << '\n';
                written = static_cast<bool>(o);
            }
            if (written) {
                fs::rename(tmp, iniPath, ec);
                written = !ec;
            }
            if (!written)
                fs::remove(tmp, ec);
            for (auto& [k, on] : order)
                if (stale.count(asciiLower(k)))
                    logf("mods: new pack '%s' is no longer in the mods folder: %s", k.c_str(),
                         written ? "removed from mods.ini" : "mods.ini could not be rewritten, ignored for this start");
            order.erase(std::remove_if(order.begin(), order.end(),
                                       [&](const auto& o) { return stale.count(asciiLower(o.first)) != 0; }),
                        order.end());
            for (auto& k : stale)
                unseen.erase(k);
        }
        for (auto& n : names)
            if (listed.insert(asciiLower(n)).second) {
                order.emplace_back(n, false);
                fresh.push_back(n);
                unseen.insert(asciiLower(n));
            }
        if (!fresh.empty()) {
            const bool isNew = !fs::exists(iniPath, ec) || fs::file_size(iniPath, ec) == 0;
            std::ofstream o(iniPath, std::ios::app);
            if (o) {
                if (isNew)
                    o << "; Drakan mods. One pack per line (folder name or zip name without .zip). Top to bottom is\n"
                         "; the load order; later packs win conflicts. Set a pack to on to enable it, off to disable.\n"
                         "; new = found but not decided yet (off; the title screen offers to enable it).\n"
                         "[mods]\n";
                for (auto& n : fresh)
                    o << n << " = new\n";
            }
            for (auto& n : fresh)
                logf("mods: new pack '%s' found: off until enabled (title screen notice or Mods menu)", n.c_str());
        }
    }
    const size_t loaded = load(modsDir, order);
    for (ModStatus& st : status_) {
        st.isNew = !st.enabled && unseen.count(asciiLower(st.key)) != 0;
        if (st.isNew && st.state == ModState::Disabled)
            st.message = "new pack, not enabled yet";
    }
    return loaded;
}

static bool validLevelName(const std::string& n, std::string& why) {
    if (n.empty() || n.size() > 80) {
        why = "name must be 1..80 characters";
        return false;
    }
    for (unsigned char c : n)
        if (c < 0x20 || c >= 0x7f || strchr("\\/:*?\"<>|;", c)) {
            why = "name has a character that cannot be part of a disc path";
            return false;
        }
    return true;
}

// ---- ModManager::load: check every listed pack, then merge the loaded ones in mods.ini order ----------------------
// Phases: findPacks (what is in the mods folder) -> per pack: open, manifest, cover, disc profile -> duplicate ids ->
// dependencies -> load order hints (warnings only) -> mergePack for each pack still Loaded.

// One mods.ini pack while load() checks and merges it.
struct PackCandidate {
    ModStatus st;
    std::shared_ptr<ModArchive> archive;
    std::string prefix; // the pack's root inside the archive ("" or "<folder>/", where its mod.toml sits)
};

namespace {

// Read caps per kind of side file (a pack cannot make the start-up read an unbounded file).
constexpr u64 kPictureMaxBytes = 8u << 20;    // previews/*.png and the Mods page cover
constexpr u64 kSmallTextMaxBytes = 64u << 10; // gameplay/*.ini, sounds/swaps.ini, credits/*.txt, glyphs.ini
constexpr u64 kSubtitleMaxBytes = 1u << 20;   // overrides/<FILE>/subtitles.ini (the full Russian dialogue sheet)
constexpr u64 kMenuIniMaxBytes = 1u << 20;    // maps/*.ini, ui/*.ini

// Every pack in the mods folder by key (folder name or zip stem, lower case) -> host path.
std::map<std::string, fs::path> findPacks(const std::string& modsDir) {
    std::map<std::string, fs::path> found;
    std::error_code ec;
    if (!fs::is_directory(modsDir, ec))
        return found;
    for (fs::directory_iterator e(modsDir, ec), end; !ec && e != end; e.increment(ec)) {
        std::error_code sec; // a failed stat skips the entry, not the rest of the scan
        bool zip = e->is_regular_file(sec) && lowerExt(e->path()) == ".zip";
        std::string stem;
        if ((e->is_directory(sec) || zip) && stemOf(e->path(), stem))
            found.emplace(asciiLower(stem), e->path());
    }
    return found;
}

// The cover: the pack's picture for the Mods page, previews/pack.png else previews/campaign-<id>.png (names matched
// case-insensitively, like the scans of mergePack).
void readCover(PackCandidate& c) {
    const std::string want1 = asciiLower(c.prefix) + "previews/pack.png",
                      want2 = asciiLower(c.prefix) + "previews/campaign-" + asciiLower(c.st.manifest.id) + ".png";
    std::string found1, found2;
    for (const auto& item : c.archive->list()) {
        const std::string lp = asciiLower(item.path);
        if (item.size == 0 || item.size > kPictureMaxBytes)
            continue;
        if (lp == want1)
            found1 = item.path;
        else if (lp == want2)
            found2 = item.path;
    }
    const std::string& pick = !found1.empty() ? found1 : found2;
    if (!pick.empty() && !c.archive->read(pick, c.st.cover))
        c.st.cover.clear();
}

// Why a pack with a readable manifest cannot run on this build (newer mod format, no or another disc profile); empty
// when it can.
std::string packRefusal(const Manifest& m, const DiscProfile& profile) {
    if (m.format > kManifestFormat)
        return "needs mod format " + std::to_string(m.format) + " (this runtime reads up to " +
               std::to_string(kManifestFormat) + ")";
    if (m.profiles.empty() && m.profileHashes.empty())
        return "manifest has no target profile (set target.profile = \"" + profile.id + "\" or \"*\")";
    // A pack may name profiles, hashes or both; each list it names has to match.
    bool pOk = m.profiles.empty(), hOk = m.profileHashes.empty();
    for (auto& p : m.profiles)
        if (p == "*" || asciiLower(p) == asciiLower(profile.id))
            pOk = true;
    for (auto& h : m.profileHashes) {
        u64 v;
        if (parseHex64(h, v) && v == profile.hash)
            hOk = true;
    }
    if (pOk && hOk)
        return {};
    std::string want;
    for (auto& p : m.profiles)
        want += (want.empty() ? "" : ",") + p;
    for (auto& h : m.profileHashes)
        want += (want.empty() ? "" : ",") + h;
    return "targets disc profile " + want + " but this build is " + profile.id + " (" + hex64(profile.hash) + ")";
}

void skip(PackCandidate& c, std::string why) {
    c.st.state = ModState::Skipped;
    c.st.message = std::move(why);
    logf("mods: skipping '%s': %s", c.st.key.c_str(), c.st.message.c_str());
}

// Duplicate ids: the pack listed earlier keeps the id.
void rejectDuplicateIds(std::vector<PackCandidate>& cands) {
    std::map<std::string, std::string> seen; // id -> key of the pack that has it
    for (auto& c : cands)
        if (c.st.state == ModState::Loaded) {
            auto r = seen.emplace(c.st.manifest.id, c.st.key);
            if (!r.second)
                skip(c, "id '" + c.st.manifest.id + "' is already used by '" + r.first->second + "'");
        }
}

// Dependencies ("id" or "id >= version"), repeated until nothing changes: skipping one pack can break the packs
// that depend on it.
void resolveDependencies(std::vector<PackCandidate>& cands) {
    for (bool changed = true; changed;) {
        changed = false;
        for (auto& c : cands) {
            if (c.st.state != ModState::Loaded)
                continue;
            for (auto& d : c.st.manifest.dependencies) {
                std::string id = d, req;
                size_t op = d.find(">=");
                if (op != std::string::npos) {
                    id = d.substr(0, op);
                    req = trim(d.substr(op + 2));
                }
                id = trim(id);
                const PackCandidate* dep = nullptr;
                for (auto& o : cands)
                    if (o.st.state == ModState::Loaded && o.st.manifest.id == id)
                        dep = &o;
                std::string why;
                if (!dep)
                    why = "needs '" + id + "', which is not installed, not enabled or was skipped";
                else if (!req.empty() && compareVersions(dep->st.manifest.version, req) < 0)
                    why = "needs '" + id + "' >= " + req + " but " + dep->st.manifest.version + " is installed";
                if (!why.empty()) {
                    skip(c, why);
                    changed = true;
                    break;
                }
            }
        }
    }
}

// Load order hints of the manifests: warnings only, the mods.ini order is authoritative.
void warnLoadOrder(const std::vector<PackCandidate>& cands) {
    std::map<std::string, size_t> pos;
    for (size_t i = 0; i < cands.size(); ++i)
        if (cands[i].st.state == ModState::Loaded)
            pos[cands[i].st.manifest.id] = i;
    for (size_t i = 0; i < cands.size(); ++i) {
        if (cands[i].st.state != ModState::Loaded)
            continue;
        const Manifest& m = cands[i].st.manifest;
        auto after = m.loadAfter;
        for (auto& d : m.dependencies)
            after.push_back(trim(d.substr(0, d.find(">="))));
        for (auto& a : after) {
            auto it = pos.find(a);
            if (it != pos.end() && it->second > i)
                logf("mods: '%s' asks to load after '%s' but mods.ini lists it later", m.id.c_str(), a.c_str());
        }
        for (auto& b : m.loadBefore) {
            auto it = pos.find(b);
            if (it != pos.end() && it->second < i)
                logf("mods: '%s' asks to load before '%s' but mods.ini lists it earlier", m.id.c_str(), b.c_str());
        }
    }
}

// The pack's glyph map (overrides/INTERFCE.TXD/glyphs.ini). Read before any of its text.ini files, whatever the archive
// order; it only affects text.ini files that declare `encoding = utf-8`.
std::shared_ptr<GlyphMap> readGlyphMap(const PackCandidate& c, const std::string& overridesRoot) {
    const std::string& mid = c.st.manifest.id;
    const std::string glyphPath = overridesRoot + asciiLower(kGlyphMapDir) + "/" + kGlyphMapName;
    for (auto& item : c.archive->list()) {
        if (asciiLower(item.path) != glyphPath)
            continue;
        std::vector<u8> b;
        if (item.size <= kSmallTextMaxBytes && c.archive->read(item.path, b))
            return parseGlyphMap(std::string(b.begin(), b.end()), "mod " + mid + ": " + item.path);
        logf("mods: %s: cannot read %s", mid.c_str(), item.path.c_str());
        return nullptr;
    }
    return nullptr;
}

// lowPath is a file directly in dir (no further '/') with the 4-character extension ext (".ini", ".png").
bool isDirectChild(const std::string& lowPath, const std::string& dir, const char* ext) {
    return lowPath.rfind(dir, 0) == 0 && lowPath.size() > dir.size() + 4 &&
           lowPath.compare(lowPath.size() - 4, 4, ext) == 0 && lowPath.find('/', dir.size()) == std::string::npos;
}

// Reads a side file of at most `cap` bytes as text; false (out untouched) when it is larger or unreadable.
bool readText(const PackCandidate& c, const ModArchive::Item& item, u64 cap, std::string& out) {
    std::vector<u8> bytes;
    if (item.size > cap || !c.archive->read(item.path, bytes))
        return false;
    out.assign(bytes.begin(), bytes.end());
    return true;
}

// The save compatibility id (SaveRecord.h, modding.md "Saves and pack builds"): the manifest's build, else the hash of
// the pack's content files.
void computeBuildId(PackCandidate& c) {
    std::vector<ContentItem> items;
    const std::string pre = asciiLower(c.prefix);
    c.st.buildDeclared = !c.st.manifest.build.empty();
    for (auto& item : c.archive->list()) {
        if (asciiLower(item.path).compare(0, pre.size(), pre) != 0 || !isContentPath(item.path.substr(pre.size())))
            continue;
        c.st.content = true;
        if (c.st.buildDeclared)
            break;
        u32 crc = item.crc;
        if (!item.hasCrc) { // folder packs: read it once (a pack that names its build is never read here)
            std::vector<u8> data;
            crc = c.archive->read(item.path, data) ? crc32Of(data.data(), data.size()) : 0;
        }
        items.push_back({item.path.substr(pre.size()), item.size, crc});
    }
    c.st.build = c.st.buildDeclared ? c.st.manifest.build : hex64(packContentHash(std::move(items)));
}

// "12 entries, 3 text lines, 2 files" for the Mods page and the log.
std::string loadSummary(const ModStatus& st) {
    auto part = [](size_t n, const char* what) { return n ? ", " + std::to_string(n) + what : std::string(); };
    return std::to_string(st.entries) + " entries, " + std::to_string(st.texts) + " text lines" +
           part(st.subtitles, " subtitle lines") + part(st.files, " files") + part(st.added, " new entries") +
           part(st.levels, " levels") + part(st.rejected, " rejected");
}

} // namespace

void ModManager::resetMerged() {
    merged_->map.clear();
    files_.clear();
    newEntries_.clear();
    levelDefs_.clear();
    extraLevels_.clear();
    mapFiles_.clear();
    previewFiles_.clear();
    uiFiles_.clear();
    creditsFiles_.clear();
    soundSwapFiles_.clear();
    bowAimFiles_.clear();
    crystalFiles_.clear();
    ootfResources_.clear();
    iceBreath_.clear();
    objectiveFiles_.clear();
    texts_ = std::make_shared<XdbTextOverride>();
    subtitles_ = std::make_shared<SdbSubtitleOverride>();
    glyphMap_.reset();
    textCount_ = subtitleCount_ = 0;
}

// The manifest's `levels`: a name that is valid and not yet registered by an earlier pack becomes a new level
// (\Levels\<name>\<name>.lvl), optionally a copy of a disc level (`level_copies` "<name> = <disc level>").
void ModManager::registerLevels(PackCandidate& c) {
    const std::string& mid = c.st.manifest.id;
    for (const std::string& ln : c.st.manifest.levels) {
        std::string why;
        if (!validLevelName(ln, why)) {
            ++c.st.rejected;
            logf("mods: %s: ignoring level '%s': %s", mid.c_str(), ln.c_str(), why.c_str());
            continue;
        }
        bool dup = false;
        for (auto& d : levelDefs_)
            if (asciiLower(d.name) == asciiLower(ln)) {
                dup = true;
                logf("mods: conflict: level '%s' is registered by '%s' and '%s'; '%s' keeps it", ln.c_str(),
                     d.modId.c_str(), mid.c_str(), d.modId.c_str());
                conflicts_.push_back({"level " + ln, d.modId, mid});
            }
        if (dup)
            continue;
        std::string copyOf;
        for (const std::string& lc : c.st.manifest.levelCopies) {
            const size_t eq = lc.find('=');
            if (eq != std::string::npos && asciiLower(trim(lc.substr(0, eq))) == asciiLower(ln))
                copyOf = trim(lc.substr(eq + 1));
        }
        levelDefs_.push_back({ln, mid, "\\Levels\\" + ln + "\\" + ln + ".lvl", -1, copyOf});
        ++c.st.levels;
    }
}

// The side files a pack may ship next to its game data (gameplay ini files, map / menu definitions, credits, sound
// swaps, pictures). True when `lowPath` is one of them (read or not): it is not game data then.
bool ModManager::takeSideFile(PackCandidate& c, const ModArchive::Item& item, const std::string& lowPath) {
    const std::string& mid = c.st.manifest.id;
    const std::string pre = asciiLower(c.prefix);
    const std::string label = "mod " + mid + ": " + item.path;
    std::string text;
    if (lowPath == pre + "gameplay/bows.ini") {
        if (readText(c, item, kSmallTextMaxBytes, text))
            bowAimFiles_.emplace_back(label, std::move(text));
        return true;
    }
    if (lowPath == pre + "gameplay/crystals.ini") {
        if (readText(c, item, kSmallTextMaxBytes, text))
            crystalFiles_.emplace_back(label, std::move(text));
        return true;
    }
    if (lowPath == pre + "gameplay/ice-breath.ini") {
        if (c.st.manifest.campaign == "ootf" && readText(c, item, kSmallTextMaxBytes, text))
            iceBreath_ = std::move(text);
        return true;
    }
    if (isDirectChild(lowPath, pre + "maps/", ".ini")) {
        if (readText(c, item, kMenuIniMaxBytes, text))
            mapFiles_.emplace_back(label, std::move(text));
        return true;
    }
    if (isDirectChild(lowPath, pre + "ui/", ".ini")) {
        if (readText(c, item, kMenuIniMaxBytes, text))
            uiFiles_.emplace_back(label, std::move(text));
        return true;
    }
    const bool firstCredits = lowPath == pre + "credits/credits.txt";
    if (firstCredits || lowPath == pre + "credits/credits-2.txt") {
        if (readText(c, item, kSmallTextMaxBytes, text)) {
            auto& credits = creditsFiles_[mid];
            (firstCredits ? credits.first : credits.second) = std::move(text);
        }
        return true;
    }
    if (lowPath == pre + "sounds/swaps.ini") {
        if (readText(c, item, kSmallTextMaxBytes, text))
            soundSwapFiles_.emplace_back(mid, std::move(text));
        return true;
    }
    if (lowPath == pre + "story/objectives.ini") {
        if (readText(c, item, kSmallTextMaxBytes, text))
            objectiveFiles_.emplace_back(mid, std::move(text));
        return true;
    }
    const std::string prevRoot = pre + "previews/";
    if (isDirectChild(lowPath, prevRoot, ".png")) {
        std::vector<u8> png;
        if (item.size <= kPictureMaxBytes && c.archive->read(item.path, png))
            previewFiles_.emplace_back(item.path.substr(prevRoot.size(), item.path.size() - prevRoot.size() - 4),
                                       std::move(png));
        return true;
    }
    return false;
}

// files/<disc path> (a whole disc file) or new/<FILE>/<type>_<id>_<sub>.bin (an SRSC entry the disc file lacks). A
// later pack wins a conflict.
void ModManager::mergeFileOrNewEntry(PackCandidate& c, const ModArchive::Item& item, const std::string& lowPath,
                                     size_t modIndex) {
    const std::string& mid = c.st.manifest.id;
    const std::string filesRoot = asciiLower(c.prefix) + "files/", newRoot = asciiLower(c.prefix) + "new/";
    const bool isFile = lowPath.rfind(filesRoot, 0) == 0;
    const std::string rest = item.path.substr((isFile ? filesRoot : newRoot).size());
    if (rest.empty() || rest.back() == '/')
        return;
    const u64 cap = isFile ? limits_.maxWholeFile : limits_.maxFileBytes;
    if (item.size == 0 || item.size > cap) {
        ++c.st.rejected;
        logf("mods: %s: rejecting %s: %llu bytes (allowed 1..%llu)", mid.c_str(), item.path.c_str(),
             (unsigned long long)item.size, (unsigned long long)cap);
        return;
    }
    if (isFile) {
        const std::string key = manglePath(rest);
        auto old = files_.find(key);
        if (old != files_.end() && old->second.modId != mid) {
            conflicts_.push_back({"file " + key, mid, old->second.modId});
            logf("mods: conflict: file %s from '%s' and '%s'; '%s' wins", key.c_str(), old->second.modId.c_str(),
                 mid.c_str(), mid.c_str());
        }
        files_[key] = PackSource{c.archive, item.path, modIndex, mid, item.size};
        ++c.st.files;
        return;
    }
    const size_t sl = rest.find('/');
    const std::string nm = sl == std::string::npos ? std::string() : rest.substr(sl + 1);
    NewEntryKey k;
    if (sl == std::string::npos || nm.find('/') != std::string::npos || nm.size() < 5 ||
        asciiLower(nm.substr(nm.size() - 4)) != ".bin" ||
        !parseEntryName(nm.substr(0, nm.size() - 4), k.type, k.id, k.sub) || k.sub == 0xFFFF) {
        ++c.st.rejected;
        logf("mods: %s: ignoring %s (want new/<FILE>/<type hex>_<id>_<sub>.bin with an exact sub)", mid.c_str(),
             item.path.c_str());
        return;
    }
    k.file = asciiUpper(rest.substr(0, sl));
    auto old = newEntries_.find(k);
    if (old != newEntries_.end() && old->second.modId != mid) {
        conflicts_.push_back({"new " + k.file, mid, old->second.modId});
        logf("mods: conflict: new entry %s %04x/%u/%u from '%s' and '%s'; '%s' wins", k.file.c_str(), k.type, k.id,
             k.sub, old->second.modId.c_str(), mid.c_str(), mid.c_str());
    }
    newEntries_[k] = PackSource{c.archive, item.path, modIndex, mid, item.size};
    ++c.st.added;
}

// overrides/<FILE>/text.ini: the pack's text lines for that disc file. textOwner ("FILE|id.lang" -> mod id) reports
// the lines a later pack takes over from an earlier one.
void ModManager::mergeTextIni(PackCandidate& c, const ModArchive::Item& item, const std::string& file,
                              const GlyphMap* glyphs, std::map<std::string, std::string>& textOwner) {
    const std::string& mid = c.st.manifest.id;
    std::vector<u8> b;
    if (!c.archive->read(item.path, b)) {
        ++c.st.rejected;
        logf("mods: %s: cannot read %s", mid.c_str(), item.path.c_str());
        return;
    }
    std::string content(b.begin(), b.end());
    c.st.texts += texts_->loadIni(file, content, glyphs);
    size_t p = content.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0; // UTF-8 BOM, as loadIni
    while (p < content.size()) {
        size_t e = content.find('\n', p);
        std::string ln = trim(content.substr(p, e == std::string::npos ? std::string::npos : e - p));
        p = e == std::string::npos ? content.size() : e + 1;
        size_t eq = ln.find('=');
        if (ln.empty() || ln[0] == ';' || ln[0] == '#' || eq == std::string::npos ||
            isTextIniDirective(ln.substr(0, eq)))
            continue;
        std::string k = asciiLower(trim(ln.substr(0, eq)));
        if (k.find('.') == std::string::npos)
            k += ".*";
        auto r = textOwner.emplace(file + "|" + k, mid);
        if (!r.second && r.first->second != mid) {
            conflicts_.push_back({file + " text " + k, mid, r.first->second});
            logf("mods: conflict: %s text %s set by '%s' and '%s'; '%s' wins", file.c_str(), k.c_str(),
                 r.first->second.c_str(), mid.c_str(), mid.c_str());
            r.first->second = mid;
        }
    }
}

// overrides/<FILE>/subtitles.ini: the pack's type-0x302 descriptor text, keyed by the exact id/sub. The glyph map is
// the pack's own, as for text.ini; later packs win the same key.
void ModManager::mergeSubtitleIni(PackCandidate& c, const ModArchive::Item& item, const std::string& file,
                                  const GlyphMap* glyphs, std::map<std::string, std::string>& textOwner) {
    const std::string& mid = c.st.manifest.id;
    std::string content;
    if (!readText(c, item, kSubtitleMaxBytes, content)) {
        ++c.st.rejected;
        logf("mods: %s: cannot read %s (or it is larger than %llu bytes)", mid.c_str(), item.path.c_str(),
             (unsigned long long)kSubtitleMaxBytes);
        return;
    }
    c.st.subtitles += subtitles_->loadIni(file, content, glyphs);
    size_t p = content.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    while (p < content.size()) {
        size_t e = content.find('\n', p);
        std::string ln = trim(content.substr(p, e == std::string::npos ? std::string::npos : e - p));
        p = e == std::string::npos ? content.size() : e + 1;
        size_t eq = ln.find('=');
        if (ln.empty() || ln[0] == ';' || ln[0] == '#' || eq == std::string::npos ||
            isTextIniDirective(ln.substr(0, eq)))
            continue;
        const std::string k = asciiLower(trim(ln.substr(0, eq)));
        const std::string ownerKey = file + "|subtitle:" + k;
        auto r = textOwner.emplace(ownerKey, mid);
        if (!r.second && r.first->second != mid) {
            conflicts_.push_back({file + " subtitle " + k, mid, r.first->second});
            logf("mods: conflict: %s subtitle %s set by '%s' and '%s'; '%s' wins", file.c_str(), k.c_str(),
                 r.first->second.c_str(), mid.c_str(), mid.c_str());
            r.first->second = mid;
        }
    }
}

// overrides/<FILE>/<type hex>_<id>_<sub|x>.bin: replaces one SRSC entry (x = every sub). A later pack wins a conflict,
// also when a wildcard sub overlaps a specific one.
void ModManager::mergeOverrideEntry(PackCandidate& c, const ModArchive::Item& item, const std::string& file,
                                    const std::string& name, size_t modIndex, const std::shared_ptr<GlyphMap>& glyphs) {
    const std::string& mid = c.st.manifest.id;
    if (name.size() < 5 || asciiLower(name.substr(name.size() - 4)) != ".bin")
        return;
    ModOverride::Key k;
    k.file = file;
    if (!parseEntryName(name.substr(0, name.size() - 4), k.type, k.id, k.sub)) {
        ++c.st.rejected;
        logf("mods: %s: ignoring file name %s (want <type hex>_<id>_<sub|x>.bin)", mid.c_str(), item.path.c_str());
        return;
    }
    if (item.size == 0 || item.size > limits_.maxFileBytes) {
        ++c.st.rejected;
        logf("mods: %s: rejecting %s: %llu bytes (allowed 1..%llu)", mid.c_str(), item.path.c_str(),
             (unsigned long long)item.size, (unsigned long long)limits_.maxFileBytes);
        return;
    }
    for (auto m = merged_->map.lower_bound(ModOverride::Key{k.file, k.type, k.id, 0});
         m != merged_->map.end() && m->first.file == k.file && m->first.type == k.type && m->first.id == k.id; ++m) {
        bool overlap = m->first.sub == k.sub || m->first.sub == 0xFFFF || k.sub == 0xFFFF;
        if (overlap && m->second.modId != mid) {
            conflicts_.push_back({keyStr(k), mid, m->second.modId});
            logf("mods: conflict: %s overlaps %s from '%s'; '%s' wins", keyStr(k).c_str(), keyStr(m->first).c_str(),
                 m->second.modId.c_str(), mid.c_str());
        }
    }
    const bool menuFont = k.file == "INTERFCE.TXD" && k.type == 0x40 && k.id == 96;
    merged_->map[k] = ModOverride::Src{c.archive, item.path, modIndex, mid, item.size, menuFont ? glyphs : nullptr};
    ++c.st.entries;
}

// Every file of one Loaded pack, sorted into side files, whole files / new entries, text lines and entry overrides.
void ModManager::mergePack(PackCandidate& c, size_t modIndex, std::map<std::string, std::string>& textOwner) {
    const std::string mid = c.st.manifest.id;
    const std::string root = asciiLower(c.prefix) + "overrides/";
    const std::string filesRoot = asciiLower(c.prefix) + "files/", newRoot = asciiLower(c.prefix) + "new/";
    const std::shared_ptr<GlyphMap> glyphs = readGlyphMap(c, root);
    if (glyphs)
        glyphMap_ = glyphs;
    registerLevels(c);
    for (auto& item : c.archive->list()) {
        const std::string lowPath = asciiLower(item.path);
        if (takeSideFile(c, item, lowPath))
            continue;
        if (lowPath.rfind(filesRoot, 0) == 0 || lowPath.rfind(newRoot, 0) == 0) {
            mergeFileOrNewEntry(c, item, lowPath, modIndex);
            continue;
        }
        if (lowPath.rfind(root, 0) != 0)
            continue;
        std::string rest = item.path.substr(root.size()); // <FILE>/<name>
        size_t sl = rest.find('/');
        if (sl == std::string::npos || sl == 0 || rest.find('/', sl + 1) != std::string::npos)
            continue;
        std::string file = asciiUpper(rest.substr(0, sl)), name = rest.substr(sl + 1);
        if (asciiLower(name) == "text.ini")
            mergeTextIni(c, item, file, glyphs.get(), textOwner);
        else if (asciiLower(name) == "subtitles.ini")
            mergeSubtitleIni(c, item, file, glyphs.get(), textOwner);
        else
            mergeOverrideEntry(c, item, file, name, modIndex, glyphs);
    }
    computeBuildId(c);
    c.st.message = loadSummary(c.st);
    logf("mods: loaded '%s' %s (%s): %s", mid.c_str(), c.st.manifest.version.c_str(), c.st.key.c_str(),
         c.st.message.c_str());
    if (c.st.content)
        logf("mods: '%s' build %s (%s)", mid.c_str(), c.st.build.c_str(),
             c.st.buildDeclared ? "from the manifest" : "content hash");
}

std::shared_ptr<const GlyphMap> ModManager::applyInterfaceFont(u16 id, u16 sub, std::vector<u8>& bytes) const {
    const ResourceId font{"INTERFCE.TXD", R"(COMMON\INTERFCE\INTERFCE.TXD)", 0x40, id, sub};
    if (!merged_ || !merged_->apply(font, bytes))
        return {};
    return merged_->find(font)->fontGlyphs;
}

size_t ModManager::load(const std::string& modsDir, const std::vector<std::pair<std::string, bool>>& order) {
    status_.clear();
    conflicts_.clear();
    const std::map<std::string, fs::path> found = findPacks(modsDir);
    // ---- per pack: archive, manifest, cover, disc profile
    std::vector<PackCandidate> cands;
    for (auto& [key, on] : order) {
        PackCandidate c;
        c.st.key = key;
        c.st.enabled = on;
        auto it = found.find(asciiLower(key));
        if (it == found.end()) {
            c.st.state = ModState::Skipped;
            c.st.message = "listed in mods.ini but not found in " + modsDir;
            if (on)
                logf("mods: %s: %s", key.c_str(), c.st.message.c_str());
            status_.push_back(std::move(c.st));
            continue;
        }
        c.st.source = it->second.string();
        std::string err;
        c.archive = openArchive(c.st.source, err);
        if (c.archive && readManifestFrom(*c.archive, c.st.manifest, c.prefix, err))
            c.st.hasManifest = true;
        else
            c.st.readError = err.empty() ? std::string("cannot be read") : err;
        if (c.archive && c.st.hasManifest)
            readCover(c); // also for a disabled pack: the Mods page shows it before it is turned on
        if (!on) {
            c.st.state = ModState::Disabled;
            c.st.message = "disabled in mods.ini";
            status_.push_back(std::move(c.st));
            continue;
        }
        c.st.state = ModState::Skipped;
        if (!c.st.hasManifest)
            c.st.message = "invalid pack: " + err;
        else if (c.st.message = packRefusal(c.st.manifest, profile_); c.st.message.empty())
            c.st.state = ModState::Loaded; // provisional: ids and dependencies are checked below
        if (c.st.state == ModState::Skipped)
            logf("mods: skipping '%s': %s", key.c_str(), c.st.message.c_str());
        cands.push_back(std::move(c));
    }
    rejectDuplicateIds(cands);
    resolveDependencies(cands);
    warnLoadOrder(cands);
    // ---- merge, in load order
    resetMerged();
    size_t loaded = 0, modIndex = 0;
    std::map<std::string, std::string> textOwner; // "FILE|id.lang" -> mod id
    for (auto& c : cands) {
        if (c.st.state == ModState::Loaded) {
            mergePack(c, ++modIndex, textOwner);
            textCount_ += c.st.texts;
            subtitleCount_ += c.st.subtitles;
            ++loaded;
        }
        status_.push_back(std::move(c.st));
    }
    return loaded;
}

// ---- files, patched containers, levels -----------------------------------------------------------------------------
static bool isSrscFile(const std::string& name) {
    static const char* const kExt[] = {".LVL", ".MOD", ".TXD", ".ODB", ".ADB", ".SDB", ".XDB", ".VDB", ".SSD", ".RRC"};
    const std::string up = asciiUpper(name);
    for (const char* e : kExt)
        if (up.size() > strlen(e) && up.compare(up.size() - strlen(e), strlen(e), e) == 0)
            return true;
    return false;
}
// Containers the guest reads with plain 0x1201 file reads: entry overrides never reach the 0x1202 override layer, so
// they are applied by rebuilding the file. (Everything else is patched per request.)
static bool isPlainReadContainer(const std::string& name) {
    const std::string up = asciiUpper(name);
    // .LVL and .ODB are read by the guest with plain file reads (no 0x1202 entry requests are ever made for them:
    // checked with DRAKAN_HLE_LOG on SYSTEM.ODB), so a per-request override never reaches them; their entry patches
    // rebuild the file.
    return up.size() > 4 && (up.compare(up.size() - 4, 4, ".LVL") == 0 || up.compare(up.size() - 4, 4, ".ODB") == 0);
}

static void fixOotfInventoryModels(std::vector<u8>& data, const Srsc& resourceModels) {
    constexpr size_t kRflClass = 80;
    constexpr size_t kFieldCount = 86;
    constexpr size_t kFields = 94;
    constexpr size_t kSpecifyAxes = kFields + 6 * 4;
    constexpr size_t kUpAxis = kFields + 7 * 4;
    constexpr size_t kSideAxis = kFields + 8 * 4;
    if (data.size() < 2)
        return;
    const size_t nameSize = rd16(data.data());
    const size_t bodyStart = 2 + nameSize;
    if (data.size() < bodyStart + kSideAxis + 4)
        return;
    std::string_view name(reinterpret_cast<const char*>(data.data() + 2), nameSize);
    while (!name.empty() && name.back() == '\0')
        name.remove_suffix(1);
    u8* body = data.data() + bodyStart;
    const auto model = static_cast<u16>(rd16(body + 2));
    const auto type = rd16(body + kRflClass);
    // Older packs lack the strip display lists that the inventory needs for these imported quivers.
    const bool legacyQuiver = (name == "Freeze Arrows" && model == 7020) || (name == "Magic Arrows" && model == 7017);
    if (legacyQuiver && type == 39 && rd16(body + 4) == 0 && !resourceModels.find(0x0211, model, 0xFFFF)) {
        body[2] = 0x9c;
        body[3] = 0x14; // StandardQuiver, model 5276
        return;
    }
    if (rd32(body + kFieldCount) < 9 || rd32(body + kSideAxis) != 0)
        return;
    const auto specify = rd32(body + kSpecifyAxes), up = rd32(body + kUpAxis);
    if (name == "Long Bow" && model == 5259 && type == 79 && specify == 0 && up == 2) {
        body[kSpecifyAxes] = 1;
        body[kUpAxis] = 1; // Y-up, X-side
    } else if (name == "Rune of Stone" && model == 7656 && type == 33 && specify == 1 && up == 1) {
        body[kUpAxis] = 0;
        body[kSideAxis] = 1; // X-up, Y-side
    }
}

static bool srscIndexOf(const std::vector<u8>& b, std::vector<SrscEntry>& out) {
    if (b.size() < 16 || memcmp(b.data(), "SRSC", 4) != 0)
        return false;
    const u32 idx = rd32(&b[6]), cnt = rd32(&b[10]);
    if (idx < 16 || idx > b.size() || (u64)cnt * 14 > b.size() - idx)
        return false;
    out.resize(cnt);
    for (u32 i = 0; i < cnt; ++i) {
        const u8* q = &b[(size_t)idx + (size_t)i * 14];
        out[i] = SrscEntry{(u16)rd16(q), (u16)rd16(q + 2), (u16)rd16(q + 4), rd32(q + 6), rd32(q + 10)};
        if ((u64)out[i].off + out[i].size > idx)
            return false;
    }
    return true;
}
static std::string baseOf(const std::string& key) {
    const size_t sl = key.find_last_of('\\');
    return sl == std::string::npos ? key : key.substr(sl + 1);
}

// Dependency paths of a level's header entry (SRSC type 0x0000: name, max width, max height, count, then per dependency
// u16 db index, u16 zero, string; strings are u16 length + bytes, NUL padded). Empty when the file is not a level.
static std::vector<std::string> levelDependencyPaths(const IsoFs& fsys, const IsoFs::Node& lvl) {
    std::vector<std::string> out;
    u8 h[16];
    if (fsys.read(lvl, 0, h, 16) != 16 || memcmp(h, "SRSC", 4) != 0)
        return out;
    const u32 idx = rd32(h + 6), cnt = rd32(h + 10);
    if (idx > lvl.size || (u64)cnt * 14 > lvl.size - idx)
        return out;
    std::vector<u8> ix((size_t)cnt * 14);
    if (fsys.read(lvl, idx, ix.data(), ix.size()) != ix.size())
        return out;
    for (u32 i = 0; i < cnt; ++i) {
        const u8* q = &ix[(size_t)i * 14];
        const u32 off = rd32(q + 6), size = rd32(q + 10);
        if (rd16(q) != 0 || size > (1u << 20) || (u64)off + size > lvl.size)
            continue;
        std::vector<u8> e(size);
        if (fsys.read(lvl, off, e.data(), size) != size)
            return out;
        size_t o = 0;
        auto str = [&](std::string& s) {
            if (o + 2 > e.size() || o + 2 + rd16(&e[o]) > e.size())
                return false;
            const size_t n = rd16(&e[o]);
            s.assign(reinterpret_cast<const char*>(&e[o + 2]), n);
            s.resize(std::min(s.size(), s.find('\0')));
            o += 2 + n;
            return true;
        };
        std::string name;
        if (!str(name) || o + 12 > e.size())
            return out;
        const u32 n = rd32(&e[o + 8]);
        o += 12;
        for (u32 k = 0; k < n; ++k) {
            std::string p;
            if (o + 4 > e.size())
                break;
            o += 4;
            if (!str(p))
                break;
            out.push_back(p);
        }
        break;
    }
    return out;
}

namespace {
// One pack member to read: `ok` and `data` are the result of `archive->read(*path, data)`.
struct PackRead {
    const ModArchive* archive = nullptr;
    const std::string* path = nullptr;
    std::vector<u8> data;
    bool ok = false;
};
// Reads every member of `jobs`, on several threads where the platform has them: a large pack is hundreds of megabytes
// of deflate data and thousands of members, seconds of work on one core, and the members are independent. The archives
// may keep their file open for the batch.
void readPackMembers(std::vector<PackRead>& jobs) {
    std::set<const ModArchive*> archives;
    for (const PackRead& j : jobs)
        archives.insert(j.archive);
    for (const ModArchive* a : archives)
        a->holdOpen(true);
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next.fetch_add(1)) < jobs.size();) {
            // An exception escaping a std::thread terminates the game: a member that cannot be read (bad_alloc on a
            // corrupt size) only fails that member.
            try {
                jobs[i].ok = jobs[i].archive->read(*jobs[i].path, jobs[i].data);
            } catch (...) {
                jobs[i].data.clear();
                jobs[i].ok = false;
            }
        }
    };
    size_t workers = 1;
#if !defined(__EMSCRIPTEN__) // the browser build keeps its fixed pthread pool for the runtime's own workers
    workers = std::min<size_t>({std::max<size_t>(std::thread::hardware_concurrency(), 1), 8, jobs.size()});
#endif
    std::vector<std::thread> pool;
    // Joins the started workers on every exit, also when emplace_back throws (a joinable std::thread destroyed
    // unjoined terminates).
    struct Joiner {
        std::vector<std::thread>& pool;
        ~Joiner() {
            for (std::thread& t : pool)
                if (t.joinable())
                    t.join();
        }
    } joiner{pool};
    try {
        for (size_t w = 1; w < workers; ++w)
            pool.emplace_back(work);
    } catch (const std::system_error&) {
        // fewer threads than asked for: the calling thread and the started workers still drain the queue
    }
    work();
    for (std::thread& t : pool)
        t.join();
    for (const ModArchive* a : archives)
        a->holdOpen(false);
}
} // namespace

// What installFiles reads from the packs, for one language root: the mounted whole files and every member the
// steps of installFiles use, in their order. Needs the packs only, not the disc, so it can be read ahead.
struct ModManager::Prefetch {
    std::string language;
    std::map<std::string, PackSource> mounted;
    std::vector<PackRead> reads;
    double readMs = 0;
};

std::shared_ptr<ModManager::Prefetch> ModManager::readFiles(const std::string& language) const {
    auto out = std::make_shared<Prefetch>();
    out->language = language;
    // English is the editor's portable pack namespace. Mount these files in the running
    // language too, while retaining their explicit paths for generated DB references.
    // Resolve collisions before installation: later packs win, and an explicit localized
    // file wins over its English fallback within the same pack.
    std::map<std::string, PackSource>& mountedFiles = out->mounted;
    mountedFiles = files_;
    if (!language.empty() && language != "ENGLISH") {
        for (const auto& [path, source] : files_) {
            if (path.rfind("ENGLISH\\", 0) != 0)
                continue;
            const std::string localized = language + path.substr(7);
            const auto existing = mountedFiles.find(localized);
            if (existing == mountedFiles.end() || existing->second.modIndex < source.modIndex)
                mountedFiles[localized] = source;
        }
    }
    // Everything the packs put on the disc is read here, at once (readPackMembers), in the order the steps of
    // installFiles use it: the whole files, the entry patches of plain-read containers, the new entries.
    std::vector<PackRead>& reads = out->reads;
    for (auto& [pk, src] : mountedFiles)
        reads.push_back({src.archive.get(), &src.path});
    for (auto& [k, src] : merged_->map)
        if (isPlainReadContainer(k.file))
            reads.push_back({src.archive.get(), &src.path});
    for (auto& [k, src] : newEntries_)
        reads.push_back({src.archive.get(), &src.path});
    const auto start = std::chrono::steady_clock::now();
    readPackMembers(reads);
    out->readMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return out;
}

void ModManager::prefetchFiles(const std::string& languageRoot) {
    prefetch_ = readFiles(manglePath(languageRoot));
}

size_t ModManager::installFiles(IsoFs& fsys) {
    ootfResources_.clear();
    size_t served = 0;
    const std::string language = fsys.languageRoot();
    using Clock = std::chrono::steady_clock;
    auto msSince = [](Clock::time_point t) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    };
    const Clock::time_point tStart = Clock::now();
    // Read ahead by prefetchFiles for this language, or read now.
    std::shared_ptr<Prefetch> fetched = std::move(prefetch_);
    prefetch_.reset();
    const bool readAhead = fetched && fetched->language == language;
    if (!readAhead)
        fetched = readFiles(language);
    std::map<std::string, PackSource>& mountedFiles = fetched->mounted;
    std::vector<PackRead>& reads = fetched->reads;
    const double readMs = fetched->readMs;
    const double aheadMs = readAhead ? readMs : 0.0; // read time that is not inside this call
    u64 readBytes = 0;
    for (const PackRead& r : reads)
        readBytes += r.data.size();
    const size_t readCount = reads.size();
    size_t nextRead = 0;
    Srsc resourceModels;
    const std::string resourceModelKey = fsys.resolveKey("\\Common\\Resources\\Resources.MOD");
    // 1. whole files: replacement or new
    for (auto& [pk, src] : mountedFiles) {
        PackRead& got = reads[nextRead++];
        std::vector<u8> b = std::move(got.data);
        if (!got.ok || b.empty()) {
            logf("mods: %s: cannot read %s, file skipped", src.modId.c_str(), src.path.c_str());
            continue;
        }
        const std::string key = fsys.resolveKey(pk);
        const std::string name = baseOf(key);
        IsoFs::Node orig;
        const bool hasOrig = fsys.findKey(key, orig) && !orig.dir;
        bool ok = true;
        if (isSrscFile(name)) {
            std::vector<SrscEntry> ne;
            if (!srscIndexOf(b, ne)) {
                logf("mods: %s: %s is not a valid SRSC container (header or index), file rejected", src.modId.c_str(),
                     src.path.c_str());
                ok = false;
            } else {
                std::vector<SrscEntry> oe;
                if (hasOrig) {
                    // header + index of the original, without reading the whole file
                    u8 h[16];
                    if (fsys.read(orig, 0, h, 16) == 16 && memcmp(h, "SRSC", 4) == 0) {
                        const u32 idx = rd32(h + 6), cnt = rd32(h + 10);
                        std::vector<u8> ix((size_t)cnt * 14);
                        if (idx <= orig.size && ix.size() <= orig.size - idx &&
                            fsys.read(orig, idx, ix.data(), ix.size()) == ix.size())
                            for (u32 i = 0; i < cnt; ++i) {
                                const u8* q = &ix[(size_t)i * 14];
                                oe.push_back(SrscEntry{(u16)rd16(q), (u16)rd16(q + 2), (u16)rd16(q + 4), rd32(q + 6),
                                                       rd32(q + 10)});
                            }
                    }
                }
                for (const SrscEntry& e : ne) {
                    if (e.size <= limits_.maxWholeEntry)
                        continue;
                    const SrscEntry* o = nullptr;
                    for (const SrscEntry& x : oe)
                        if (x.type == e.type && x.id == e.id && x.sub == e.sub)
                            o = &x;
                    if (hasOrig && !(o && o->size > limits_.maxWholeEntry)) {
                        logf("mods: %s: %s entry %04x/%u/%u is %u bytes, past the %u byte whole-entry limit of the "
                             "resource loader (original %s); file rejected",
                             src.modId.c_str(), src.path.c_str(), e.type, e.id, e.sub, e.size, limits_.maxWholeEntry,
                             o ? (std::to_string(o->size) + " bytes").c_str() : "has no such entry");
                        ok = false;
                        break;
                    }
                    if (!hasOrig)
                        logf("mods: %s: %s entry %04x/%u/%u is %u bytes (past 0x%x; fine only if the engine streams "
                             "that type in chunks)",
                             src.modId.c_str(), src.path.c_str(), e.type, e.id, e.sub, e.size, limits_.maxWholeEntry);
                }
                if (ok && key == resourceModelKey)
                    resourceModels.entries = std::move(ne);
            }
        }
        if (!ok)
            continue;
        const u64 n = b.size();
        fsys.addMemoryFile(key, std::move(b));
        ++served;
        logf("mods: %s: %s %s (%llu bytes)", src.modId.c_str(), hasOrig ? "replaced" : "added", key.c_str(),
             (unsigned long long)n);
    }

    const double filesMs = msSince(tStart) + aheadMs - readMs;
    // 2. entry patches of containers read with plain file reads (.LVL overrides) and `new/` entries
    struct Item {
        size_t modIndex;
        int wild; // 0 = x sub (applied first), 1 = exact
        SrscPatch patch;
    };
    std::map<std::string, std::vector<Item>> byFile;
    for (auto& [k, src] : merged_->map) {
        if (!isPlainReadContainer(k.file))
            continue;
        SrscPatch p;
        p.type = k.type;
        p.id = k.id;
        p.sub = k.sub;
        PackRead& got = reads[nextRead++];
        p.data = std::move(got.data);
        if (!got.ok || p.data.empty()) {
            logf("mods: %s: cannot read %s", src.modId.c_str(), src.path.c_str());
            continue;
        }
        byFile[k.file].push_back({src.modIndex, k.sub == 0xFFFF ? 0 : 1, std::move(p)});
    }
    for (auto& [k, src] : newEntries_) {
        SrscPatch p;
        p.type = k.type;
        p.id = k.id;
        p.sub = k.sub;
        p.add = true;
        PackRead& got = reads[nextRead++];
        p.data = std::move(got.data);
        if (!got.ok || p.data.empty()) {
            logf("mods: %s: cannot read %s", src.modId.c_str(), src.path.c_str());
            continue;
        }
        if (src.modId == "ootf-levels" && k.file == "RESOURES.ODB" && p.type == 0x0102) {
            fixOotfInventoryModels(p.data, resourceModels);
            if (p.data.size() >= 2) {
                const size_t size = rd16(p.data.data());
                if (size && size <= p.data.size() - 2) {
                    std::string name(reinterpret_cast<const char*>(p.data.data() + 2), size);
                    while (!name.empty() && name.back() == '\0')
                        name.pop_back();
                    if (!name.empty())
                        ootfResources_[name] = 0x30000u | k.id;
                }
            }
        }
        byFile[k.file].push_back({src.modIndex, 1, std::move(p)});
    }
    for (auto& [file, items] : byFile) {
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            return std::tie(a.modIndex, a.wild) < std::tie(b.modIndex, b.wild);
        });
        std::vector<SrscPatch> patches;
        for (Item& it : items)
            patches.push_back(std::move(it.patch));
        std::vector<std::string> targets;
        static const char* const kLangs[] = {"ENGLISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH"};
        const std::string lang = fsys.languageRoot();
        for (auto& [key, n] : fsys.entries()) {
            if (n.dir || !(key == file || (key.size() > file.size() && key[key.size() - file.size() - 1] == '\\' &&
                                           key.compare(key.size() - file.size(), file.size(), file) == 0)))
                continue;
            // only the running language tree (the other trees have their own entry sizes and are never read)
            const std::string first = key.substr(0, key.find('\\'));
            bool otherLang = false;
            for (const char* l : kLangs)
                otherLang = otherLang || (first == l && first != lang);
            if (!otherLang)
                targets.push_back(key);
        }
        if (targets.empty())
            logf("mods: no file named %s on the disc, %zu entry patch(es) dropped", file.c_str(), patches.size());
        for (const std::string& key : targets) {
            IsoFs::Node n;
            if (!fsys.findKey(key, n))
                continue;
            std::vector<u8> out, err_;
            std::string err;
            if (!patchSrsc(fsys.readAll(n), patches, out, err)) {
                logf("mods: cannot patch %s: %s", key.c_str(), err.c_str());
                continue;
            }
            const size_t osz = out.size();
            fsys.addMemoryFile(key, std::move(out));
            ++served;
            logf("mods: %s rebuilt with %zu entry patch(es) (%llu -> %zu bytes)", key.c_str(), patches.size(),
                 (unsigned long long)n.size, osz);
        }
    }

    // The start-up cost of the packs, for the log (scripts/perf/load_phases.py reads it).
    if (readCount)
        logf("mods: pack files installed in %.0f ms: %zu members (%.1f MB) read in %.0f ms%s, whole files %.0f ms, "
             "containers rebuilt in %.0f ms",
             msSince(tStart) + aheadMs, readCount, (double)readBytes / (1024.0 * 1024.0), readMs,
             readAhead ? " (ahead of the install)" : "", filesMs, msSince(tStart) + aheadMs - readMs - filesMs);
    // 3. LEVELLST.TXT
    if (!levelDefs_.empty()) {
        IsoFs::Node ln;
        const std::string lkey = fsys.resolveKey("LEVELLST.TXT");
        std::vector<std::string> lines;
        if (fsys.lookup("LEVELLST.TXT", ln) && !ln.dir) {
            std::vector<u8> raw = fsys.readAll(ln);
            std::string text(raw.begin(), raw.end());
            for (size_t p = 0; p < text.size();) {
                size_t e = text.find('\n', p);
                std::string l = trim(text.substr(p, e == std::string::npos ? std::string::npos : e - p));
                p = e == std::string::npos ? text.size() : e + 1;
                if (!l.empty())
                    lines.push_back(l);
            }
        }
        const size_t originalSize = lines.size();
        for (ExtraLevel d : levelDefs_) {
            IsoFs::Node lvl;
            if (!fsys.lookup(d.path, lvl) || lvl.dir) {
                logf("mods: %s: level '%s' not registered: no file %s on the disc (ship it as files/<ENGLISH/LEVELS/"
                     "...>)",
                     d.modId.c_str(), d.name.c_str(), fsys.resolveKey(d.path).c_str());
                continue;
            }
            const std::string path = asciiLower(d.path);
            if (std::any_of(lines.begin(), lines.end(),
                            [&](const std::string& line) { return asciiLower(line) == path; })) {
                logf("mods: %s: level '%s' is already in LEVELLST.TXT", d.modId.c_str(), d.name.c_str());
                continue;
            }
            d.listIndex = (int)lines.size();
            lines.push_back(d.path);
            extraLevels_.push_back(d);
            logf("mods: %s: level '%s' registered at list index %d", d.modId.c_str(), d.name.c_str(), d.listIndex);
        }
        if (lines.size() != originalSize) {
            std::string out;
            for (const auto& line : lines)
                out += line + "\r\n";
            fsys.addMemoryFile(lkey, std::vector<u8>(out.begin(), out.end()));
            ++served;
        }
    }

    // 4. level databases a pack level names without a folder. A dependency path is relative to the level's folder, and
    // a disc level names its own database by its bare name (the intro's "Level 0 - Intro"). A level converted on such a
    // template inherits the bare name, so the engine looks for that database next to the converted level, finds
    // nothing and never finishes the load (GitHub issue 1: Order of the Flame packs converted on the intro template).
    // Serve the sibling level folder's database files there, in whichever language tree runs.
    for (const ExtraLevel& d : levelDefs_) {
        IsoFs::Node lvl;
        if (!fsys.lookup(d.path, lvl) || lvl.dir)
            continue;
        const size_t sl = lvl.key.find_last_of('\\');
        const size_t ps = sl == std::string::npos ? std::string::npos : lvl.key.find_last_of('\\', sl - 1);
        if (ps == std::string::npos)
            continue;
        const std::string levelDir = lvl.key.substr(0, sl), levelsDir = lvl.key.substr(0, ps);
        for (const std::string& dep : levelDependencyPaths(fsys, lvl)) {
            if (dep.empty() || dep.find_first_of("\\/") != std::string::npos ||
                (dep.size() >= 7 && asciiLower(dep.substr(dep.size() - 7)) == "_splats"))
                continue;
            const std::string stem = mangleComponent(dep);
            auto hasStem = [&](const std::string& dir) {
                std::vector<std::string> keys;
                for (const std::string& k : fsys.listDir(dir)) {
                    const std::string nm = baseOf(k);
                    if (nm.size() > stem.size() + 1 && nm.compare(0, stem.size() + 1, stem + ".") == 0)
                        keys.push_back(k);
                }
                return keys;
            };
            if (!hasStem(levelDir).empty())
                continue;
            const std::string from = levelsDir + "\\" + stem;
            size_t n = 0;
            for (const std::string& k : hasStem(from)) {
                const std::string nm = baseOf(k);
                IsoFs::Node src;
                if (asciiUpper(nm.substr(nm.size() - 4)) == ".LVL" || !fsys.findKey(k, src) || src.dir)
                    continue;
                fsys.addAlias(levelDir + "\\" + nm, src);
                ++n;
            }
            if (n)
                logf("mods: %s: level '%s' names the database '%s' without a folder; serving the %zu file(s) of %s "
                     "next to it (the level was converted on that level as its template)",
                     d.modId.c_str(), d.name.c_str(), dep.c_str(), n, from.c_str());
            else
                logf("mods: %s: level '%s' depends on '%s' next to it, which is not on the disc; the level will not "
                     "load (convert it again with Level 1A - Surdana as the template)",
                     d.modId.c_str(), d.name.c_str(), dep.c_str());
            served += n;
        }
    }
    return served;
}

std::vector<std::string> ModManager::report() const {
    std::vector<std::string> v;
    for (auto& s : status_) {
        const char* st = s.state == ModState::Loaded ? "loaded" : s.state == ModState::Disabled ? "off" : "skipped";
        std::string name = s.hasManifest ? s.manifest.name + " " + s.manifest.version : s.key;
        v.push_back(std::string(st) + ": " + name + " - " + s.message);
    }
    for (auto& c : conflicts_)
        v.push_back("conflict: " + c.what + " ('" + c.winner + "' overrides '" + c.loser + "')");
    return v;
}

} // namespace hle::mods
