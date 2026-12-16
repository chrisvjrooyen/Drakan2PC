#include "hle/SaveBundle.h"
#include "hle/ModPack.h"
#include "hle/SaveUpgrade.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

namespace hle::saves {
namespace {

constexpr char kMagic[8] = {'D', 'R', 'K', 'S', 'A', 'V', 'E', '1'};
constexpr u16 kSrscVersion = 0x101;
// The entry types the game's saves and level states hold (every genuine save checked had only these).
constexpr u16 kEntryTypes[] = {0x21, 0x22, 0x23, 0x24, 0x51, 0x102, 0x104, 0x302, 0x311, 0x400, 0x401, 0x402};

u16 rd16(const u8* p) {
    return static_cast<u16>(p[0] | (p[1] << 8));
}
u32 rd32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}
void put16(std::vector<u8>& v, size_t x) {
    v.push_back(static_cast<u8>(x));
    v.push_back(static_cast<u8>(x >> 8));
}
void put32(std::vector<u8>& v, size_t x) {
    put16(v, x & 0xFFFF);
    put16(v, (x >> 16) & 0xFFFF);
}

bool endsWith(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Characters a level title can bring into a file name. Path separators, drive colons, wildcards, quotes, pipes and
// control characters are not among them.
bool safeNameChar(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u >= 0x7f)
        return false;
    return std::strchr("/\\:*?\"<>|", c) == nullptr;
}

// Windows device names (CON, NUL, COM1, ...) open a device whatever the extension.
bool deviceName(const std::string& stem) {
    std::string base = lower(stem.substr(0, stem.find('.')));
    while (!base.empty() && base.back() == ' ')
        base.pop_back();
    static const std::set<std::string> kDevices = {"con",  "prn",  "aux",  "nul",  "com1", "com2", "com3", "com4",
                                                   "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3",
                                                   "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    return kDevices.count(base) != 0;
}

bool levelKnown(const std::string& stem, const std::vector<std::string>& levels) {
    return std::any_of(levels.begin(), levels.end(), [&](const std::string& l) { return stemNamesLevel(stem, l); });
}

bool textRecord(const std::vector<u8>& d) {
    return std::all_of(d.begin(), d.end(),
                       [](u8 c) { return c == '\n' || c == '\r' || c == '\t' || (c >= 0x20 && c < 0x7f); });
}

} // namespace

FileKind classifyName(const std::string& name, std::string* stem) {
    if (stem)
        stem->clear();
    if (name.empty() || name.size() > kMaxNameLength || !std::all_of(name.begin(), name.end(), safeNameChar) ||
        name.find("..") != std::string::npos || name.front() == ' ' || name.front() == '.')
        return FileKind::None;
    if (name == "icon.sys")
        return FileKind::Icon;
    struct Suffix {
        const char* text;
        FileKind kind;
    };
    static const Suffix kSuffixes[] = {{".rsg.mods", FileKind::Record},
                                       {".rlt.mods", FileKind::Record},
                                       {".rsg", FileKind::Save},
                                       {".rlt", FileKind::LevelState}};
    for (const Suffix& s : kSuffixes) {
        if (!endsWith(name, s.text))
            continue;
        const std::string st = name.substr(0, name.size() - std::strlen(s.text));
        // The stem itself has no extension of its own ("x.rsg.rsg") and is not a device name.
        if (st.empty() || st.find('.') != std::string::npos || deviceName(st))
            return FileKind::None;
        if (stem)
            *stem = st;
        return s.kind;
    }
    return FileKind::None;
}

bool stemNamesLevel(const std::string& stem, const std::string& level) {
    return !stem.empty() && !level.empty() && hle::mods::ruleLevelMatches(level, stem);
}

bool checkSaveContainer(const std::vector<u8>& d, bool save, std::string& err) {
    if (d.size() < 16 + 14 || d.size() > kMaxSaveFileBytes) {
        err = "size out of range";
        return false;
    }
    if (std::memcmp(d.data(), "SRSC", 4) != 0 || rd16(&d[4]) != kSrscVersion || rd16(&d[14]) != 0) {
        err = "not a save container";
        return false;
    }
    const u32 idx = rd32(&d[6]), cnt = rd32(&d[10]);
    if (idx < 16 || cnt == 0 || cnt > kMaxEntries || idx > d.size() || static_cast<u64>(cnt) * 14 > d.size() - idx) {
        err = "index out of range";
        return false;
    }
    struct Ent {
        u16 type;
        u32 off, size;
    };
    std::vector<Ent> ents;
    ents.reserve(cnt);
    int tables[3] = {0, 0, 0}; // 0x21, 0x22, 0x24
    int screens = 0;           // 0x23
    for (u32 i = 0; i < cnt; ++i) {
        const u8* q = &d[static_cast<size_t>(idx) + static_cast<size_t>(i) * 14];
        const Ent e{rd16(q), rd32(q + 6), rd32(q + 10)};
        if (std::find(std::begin(kEntryTypes), std::end(kEntryTypes), e.type) == std::end(kEntryTypes)) {
            err = "unknown entry type";
            return false;
        }
        if (e.off < 16 || e.size < 8 || static_cast<u64>(e.off) + e.size > idx) {
            err = "entry outside the data region";
            return false;
        }
        tables[0] += e.type == 0x21;
        tables[1] += e.type == 0x22;
        tables[2] += e.type == 0x24;
        screens += e.type == 0x23;
        ents.push_back(e);
    }
    if (tables[0] != 1 || tables[1] != 1 || tables[2] != 1 || screens > (save ? 1 : 0)) {
        err = "unexpected tables";
        return false;
    }
    std::vector<Ent> sorted = ents;
    std::sort(sorted.begin(), sorted.end(), [](const Ent& a, const Ent& b) { return a.off < b.off; });
    for (size_t i = 1; i < sorted.size(); ++i)
        if (static_cast<u64>(sorted[i - 1].off) + sorted[i - 1].size > sorted[i].off) {
            err = "entries overlap";
            return false;
        }
    size_t inflated = 0;
    std::vector<u8> out;
    for (const Ent& e : ents) {
        const u8* p = &d[e.off];
        // zlib: deflate, 32 KiB window at most, header check, no preset dictionary.
        if ((p[0] & 0x0F) != 8 || (p[0] >> 4) > 7 || ((p[0] << 8) | p[1]) % 31 != 0 || (p[1] & 0x20) != 0 ||
            !hle::mods::inflateRaw(p + 2, e.size - 2, out, kMaxEntryInflated) || out.empty()) {
            err = "an entry does not inflate";
            return false;
        }
        inflated += out.size();
        if (inflated > kMaxInflatedTotal) {
            err = "entries inflate too large";
            return false;
        }
    }
    return true;
}

bool checkFile(const File& f, const std::vector<std::string>& levels, std::string& err) {
    std::string stem;
    const FileKind kind = classifyName(f.name, &stem);
    if (kind == FileKind::None) {
        err = "not a save file name";
        return false;
    }
    if (kind != FileKind::Icon && !levelKnown(stem, levels)) {
        err = "not a level of this game";
        return false;
    }
    switch (kind) {
        case FileKind::Icon:
            if (f.data.size() != kIconSysBytes || std::memcmp(f.data.data(), "PS2D", 4) != 0) {
                err = "not a memory card icon";
                return false;
            }
            return true;
        case FileKind::Record:
            if (f.data.empty() || f.data.size() > kMaxRecordBytes || !textRecord(f.data)) {
                err = "not a pack record";
                return false;
            }
            return true;
        case FileKind::Save:
        case FileKind::LevelState:
            return checkSaveContainer(f.data, kind == FileKind::Save, err);
        case FileKind::None:
            break;
    }
    err = "not a save file name";
    return false;
}

bool pack(const std::vector<File>& files, std::vector<u8>& out, std::string& err) {
    out.clear();
    if (files.empty() || files.size() > kMaxFiles) {
        err = "file count out of range";
        return false;
    }
    std::set<std::string> seen;
    size_t total = sizeof kMagic + 4;
    for (const File& f : files) {
        if (classifyName(f.name) == FileKind::None) {
            err = "not a save file name: " + f.name;
            return false;
        }
        if (!seen.insert(lower(f.name)).second) {
            err = "a name repeats: " + f.name;
            return false;
        }
        if (f.data.empty() || f.data.size() > kMaxSaveFileBytes) {
            err = "file size out of range: " + f.name;
            return false;
        }
        total += 2 + f.name.size() + 4 + f.data.size();
    }
    if (total > kMaxBytes) {
        err = "too large";
        return false;
    }
    out.reserve(total);
    out.insert(out.end(), std::begin(kMagic), std::end(kMagic));
    put32(out, files.size());
    for (const File& f : files) {
        put16(out, f.name.size());
        out.insert(out.end(), f.name.begin(), f.name.end());
        put32(out, f.data.size());
        out.insert(out.end(), f.data.begin(), f.data.end());
    }
    return true;
}

bool unpack(const std::vector<u8>& blob, const std::vector<std::string>& levels, std::vector<File>& out,
            std::string& saveStem, std::string& err) {
    out.clear();
    saveStem.clear();
    const auto fail = [&](const std::string& why) {
        out.clear();
        saveStem.clear();
        err = why;
        return false;
    };
    if (blob.size() > kMaxBytes || blob.size() < sizeof kMagic + 4 || std::memcmp(blob.data(), kMagic, 8) != 0)
        return fail("not a save bundle");
    size_t pos = sizeof kMagic;
    const u32 count = rd32(&blob[pos]);
    pos += 4;
    if (count == 0 || count > kMaxFiles)
        return fail("file count out of range");
    std::set<std::string> seen;
    int saves = 0;
    for (u32 i = 0; i < count; ++i) {
        if (blob.size() - pos < 2)
            return fail("cut short");
        const size_t nameLen = rd16(&blob[pos]);
        pos += 2;
        if (nameLen == 0 || nameLen > kMaxNameLength || blob.size() - pos < nameLen + 4)
            return fail("cut short");
        File f;
        f.name.assign(reinterpret_cast<const char*>(&blob[pos]), nameLen);
        pos += nameLen;
        const size_t size = rd32(&blob[pos]);
        pos += 4;
        if (size == 0 || size > kMaxSaveFileBytes || blob.size() - pos < size)
            return fail("file size out of range");
        f.data.assign(blob.begin() + static_cast<std::ptrdiff_t>(pos),
                      blob.begin() + static_cast<std::ptrdiff_t>(pos + size));
        pos += size;
        if (!seen.insert(lower(f.name)).second)
            return fail("a name repeats");
        std::string why;
        if (!checkFile(f, levels, why))
            return fail(why + ": " + f.name);
        std::string stem;
        if (classifyName(f.name, &stem) == FileKind::Save) {
            ++saves;
            saveStem = stem;
        }
        out.push_back(std::move(f));
    }
    if (pos != blob.size())
        return fail("bytes after the last file");
    if (saves != 1)
        return fail("not exactly one save");
    // A pack record belongs to a save or level state in the bundle.
    for (const File& f : out)
        if (classifyName(f.name) == FileKind::Record &&
            !seen.count(lower(f.name.substr(0, f.name.size() - std::strlen(".mods")))))
            return fail("a pack record without its save: " + f.name);
    return true;
}

} // namespace hle::saves
