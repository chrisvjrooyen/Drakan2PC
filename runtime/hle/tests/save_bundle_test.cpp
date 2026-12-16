// save_bundle_test: the co-op save bundle (SaveBundle.h): round trip and every refusal of a received bundle.
// Synthetic saves only. DRAKAN_SAVE_BUNDLE_SAMPLES=<card folder> also checks every .rsg / .rlt below it (the player's
// own saves, never committed) against checkSaveContainer.
#include "hle/ModPack.h"
#include "hle/SaveBundle.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace hle;
using namespace hle::saves;
namespace fs = std::filesystem;

static int g_fail = 0, g_pass = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (c)                                                                                                         \
            ++g_pass;                                                                                                  \
        else {                                                                                                         \
            ++g_fail;                                                                                                  \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                      \
        }                                                                                                              \
    } while (0)

static void p16(std::vector<u8>& v, u32 x) {
    v.push_back(static_cast<u8>(x));
    v.push_back(static_cast<u8>(x >> 8));
}
static void p32(std::vector<u8>& v, u32 x) {
    p16(v, x & 0xFFFF);
    p16(v, x >> 16);
}
static void w32(std::vector<u8>& v, size_t at, u32 x) {
    for (int i = 0; i < 4; ++i)
        v[at + i] = static_cast<u8>(x >> (8 * i));
}

// A save of the game's shape: SRSC 0x101, the tables 0x21 / 0x22 / 0x24, a few records, a screenshot (0x23) in a save.
static std::vector<u8> srsc(bool save, size_t records = 3, size_t pad = 40) {
    std::vector<u16> types = {0x21, 0x22, 0x24, 0x51};
    if (save)
        types.push_back(0x23);
    for (size_t i = 0; i < records; ++i)
        types.push_back(0x102);
    std::vector<u8> d = {'S', 'R', 'S', 'C'};
    p16(d, 0x101);
    p32(d, 0); // index offset, set below
    p32(d, static_cast<u32>(types.size()));
    p16(d, 0);
    struct E {
        u16 type;
        u32 off, size;
    };
    std::vector<E> ents;
    for (size_t i = 0; i < types.size(); ++i) {
        std::vector<u8> payload(pad + i, static_cast<u8>(i));
        const std::vector<u8> z = mods::zlibStored(payload);
        ents.push_back({types[i], static_cast<u32>(d.size()), static_cast<u32>(z.size())});
        d.insert(d.end(), z.begin(), z.end());
    }
    w32(d, 6, static_cast<u32>(d.size()));
    for (size_t i = 0; i < ents.size(); ++i) {
        p16(d, ents[i].type);
        p16(d, static_cast<u32>(i));
        p16(d, 0);
        p32(d, ents[i].off);
        p32(d, ents[i].size);
    }
    return d;
}

static std::vector<u8> icon() {
    std::vector<u8> d(kIconSysBytes, 0);
    d[0] = 'P', d[1] = 'S', d[2] = '2', d[3] = 'D';
    return d;
}

static std::vector<u8> text(const std::string& s) {
    return {s.begin(), s.end()};
}

static const std::vector<std::string> kLevels = {"Level 1A - Surdana", "Level 1B - Kragmor",
                                                 "Level 1E - Inquisitor's Lair", "OotF 02 - Ruined Village Book"};

static std::vector<File> slot() {
    return {{"Level 1B - Kragmor.rsg", srsc(true)},         {"Level 1B - Kragmor.rsg.mods", text("format = 1\n")},
            {"Level 1A - Surdana.rlt", srsc(false, 5)},     {"Level 1E - Inquisitor's Lair.rlt", srsc(false)},
            {"OotF 02 - Ruined Village .rlt", srsc(false)}, {"icon.sys", icon()}};
}

static bool unpacks(const std::vector<u8>& blob) {
    std::vector<File> out;
    std::string stem, err;
    return unpack(blob, kLevels, out, stem, err);
}

// The bundle of `files` written by hand (pack() refuses bad names, the server could send anything).
static std::vector<u8> raw(const std::vector<File>& files) {
    std::vector<u8> d = {'D', 'R', 'K', 'S', 'A', 'V', 'E', '1'};
    p32(d, static_cast<u32>(files.size()));
    for (const File& f : files) {
        p16(d, static_cast<u32>(f.name.size()));
        d.insert(d.end(), f.name.begin(), f.name.end());
        p32(d, static_cast<u32>(f.data.size()));
        d.insert(d.end(), f.data.begin(), f.data.end());
    }
    return d;
}

static void testRoundTrip() {
    std::vector<u8> blob;
    std::string err;
    CHECK(pack(slot(), blob, err));
    std::vector<File> out;
    std::string stem;
    CHECK(unpack(blob, kLevels, out, stem, err));
    CHECK(stem == "Level 1B - Kragmor");
    CHECK(out.size() == slot().size());
    for (size_t i = 0; i < out.size() && i < slot().size(); ++i)
        CHECK(out[i].name == slot()[i].name && out[i].data == slot()[i].data);
    CHECK(raw(slot()) == blob);
}

static void testNames() {
    std::string stem;
    CHECK(classifyName("Level 1A - Surdana.rsg", &stem) == FileKind::Save && stem == "Level 1A - Surdana");
    CHECK(classifyName("Level 1A - Surdana.rlt") == FileKind::LevelState);
    CHECK(classifyName("Level 1A - Surdana.rlt.mods") == FileKind::Record);
    CHECK(classifyName("icon.sys") == FileKind::Icon);
    for (const char* bad : {"",
                            "../Level 1A - Surdana.rsg",
                            "..\\x.rsg",
                            "a/b.rsg",
                            "a\\b.rsg",
                            "C:x.rsg",
                            "x.rsg.rsg",
                            "x.exe",
                            "Level 1A - Surdana.rsg.1234.preview.png",
                            "FolderIcon.ico",
                            "BESCES-50006Slot1",
                            ".rsg",
                            " x.rsg",
                            "..rsg",
                            "CON.rsg",
                            "nul .rlt",
                            "com1.rlt",
                            "x\n.rsg",
                            "x?.rsg",
                            "x*.rsg",
                            "x|y.rsg",
                            "x\".rsg",
                            "x<y.rsg",
                            "ICON.SYS"})
        CHECK(classifyName(bad) == FileKind::None);
    CHECK(classifyName(std::string(kMaxNameLength - 4, 'a') + ".rsg") == FileKind::Save);
    CHECK(classifyName(std::string(kMaxNameLength - 3, 'a') + ".rsg") == FileKind::None);
    CHECK(classifyName(std::string("x\0y.rsg", 7)) == FileKind::None);
    CHECK(stemNamesLevel("OotF 02 - Ruined Village ", "OotF 02 - Ruined Village Book"));
    CHECK(!stemNamesLevel("Level 1", "Level 1A - Surdana")); // a short stem must be the whole title
}

static void testRefusals() {
    std::vector<u8> good;
    std::string err;
    CHECK(pack(slot(), good, err));
    CHECK(unpacks(good));

    // container
    CHECK(!unpacks({}));
    {
        auto b = good;
        b[0] = 'X';
        CHECK(!unpacks(b));
    }
    {
        auto b = good;
        b.push_back(0); // bytes after the last file
        CHECK(!unpacks(b));
    }
    {
        auto b = good;
        b.resize(b.size() - 1); // cut short
        CHECK(!unpacks(b));
    }
    {
        auto b = good;
        w32(b, 8, 0); // no files
        CHECK(!unpacks(b));
        w32(b, 8, 0xFFFFFFFF); // huge count
        CHECK(!unpacks(b));
        w32(b, 8, static_cast<u32>(slot().size() + 1)); // more files than there are
        CHECK(!unpacks(b));
    }
    {
        auto b = good;
        w32(b, 12 + 2 + std::string("Level 1B - Kragmor.rsg").size(), 0x7FFFFFFF); // a size past the end
        CHECK(!unpacks(b));
    }
    {
        std::vector<u8> big(kMaxBytes + 1, 0);
        std::copy(good.begin(), good.begin() + 12, big.begin());
        CHECK(!unpacks(big));
    }
    // names (raw: pack() refuses them itself)
    for (const char* bad : {"../escape.rsg", "..\\escape.rsg", "C:\\Windows\\x.rsg", "/abs.rsg", "x.dll", "CON.rlt",
                            "Level 9 - Nowhere.rlt", "Level 1A - Surdana.rlt.mods"}) {
        auto files = slot();
        files.push_back({bad, srsc(false)});
        CHECK(!unpacks(raw(files)));
        std::vector<u8> out;
        CHECK(!pack(files, out, err) || std::string(bad) == "Level 9 - Nowhere.rlt" ||
              std::string(bad) == "Level 1A - Surdana.rlt.mods");
    }
    {
        auto files = slot();
        files.push_back({"level 1a - surdana.RLT", srsc(false)}); // not lower case: no such extension
        CHECK(!unpacks(raw(files)));
        files.back().name = "level 1a - surdana.rlt"; // the same file once more (case ignored)
        CHECK(!unpacks(raw(files)));
        std::vector<u8> out;
        CHECK(!pack(files, out, err));
    }
    { // exactly one save
        auto files = slot();
        files.push_back({"Level 1A - Surdana.rsg", srsc(true)});
        CHECK(!unpacks(raw(files)));
        files = slot();
        files.erase(files.begin(), files.begin() + 2);
        CHECK(!unpacks(raw(files)));
    }
    { // a record without its save
        auto files = slot();
        files.push_back({"Level 1B - Kragmor.rlt.mods", text("format = 1\n")});
        CHECK(!unpacks(raw(files)));
    }
    // contents
    {
        auto files = slot();
        files[5].data.pop_back(); // icon.sys of another size
        CHECK(!unpacks(raw(files)));
        files = slot();
        files[5].data[0] = 'X';
        CHECK(!unpacks(raw(files)));
        files = slot();
        files[1].data = text("format = 1\n\x01");
        CHECK(!unpacks(raw(files)));
        files[1].data = std::vector<u8>(kMaxRecordBytes + 1, 'a');
        CHECK(!unpacks(raw(files)));
        files = slot();
        files[0].data = std::vector<u8>(kMaxSaveFileBytes + 1, 0);
        CHECK(!unpacks(raw(files)));
    }
}

static void testContainer() {
    std::string err;
    CHECK(checkSaveContainer(srsc(true), true, err));
    CHECK(checkSaveContainer(srsc(false), false, err));
    CHECK(!checkSaveContainer(srsc(true), false, err)); // a level state has no screenshot
    {
        auto d = srsc(false);
        d.insert(d.end(), 100, 0); // bytes after the index (a longer save the game overwrote in place) are fine
        CHECK(checkSaveContainer(d, false, err));
    }
    const auto bad = [&](auto edit, bool save = false) {
        auto d = srsc(save);
        edit(d);
        std::string e;
        return !checkSaveContainer(d, save, e);
    };
    CHECK(bad([](std::vector<u8>& d) { d[0] = 'X'; }));
    CHECK(bad([](std::vector<u8>& d) { d[4] = 2; }));                              // another version
    CHECK(bad([](std::vector<u8>& d) { d[14] = 1; }));                             // header pad
    CHECK(bad([](std::vector<u8>& d) { w32(d, 6, 8); }));                          // index inside the header
    CHECK(bad([](std::vector<u8>& d) { w32(d, 6, static_cast<u32>(d.size())); })); // index past the end
    CHECK(bad([](std::vector<u8>& d) { w32(d, 10, 0); }));                         // no entries
    CHECK(bad([](std::vector<u8>& d) { w32(d, 10, 0x10000000); }));                // a count the file cannot hold
    CHECK(bad([](std::vector<u8>& d) { w32(d, 10, kMaxEntries + 1); }));
    const auto entry = [](std::vector<u8>& d, size_t i) { return static_cast<size_t>(d[6] | d[7] << 8) + i * 14; };
    CHECK(bad([&](std::vector<u8>& d) { d[entry(d, 4)] = 0x77; }));                // an unknown entry type
    CHECK(bad([&](std::vector<u8>& d) { w32(d, entry(d, 4) + 6, 2); }));           // data inside the header
    CHECK(bad([&](std::vector<u8>& d) { w32(d, entry(d, 4) + 10, 0x7FFFFFF0); })); // data past the index
    CHECK(bad([&](std::vector<u8>& d) { w32(d, entry(d, 4) + 6, 16); }));          // overlaps the first entry
    CHECK(bad([&](std::vector<u8>& d) { d[entry(d, 1)] = 0x21; }));                // two 0x21 tables, no 0x22
    const auto setType = [&](std::vector<u8>& d, size_t i, u16 t) {
        d[entry(d, i)] = static_cast<u8>(t);
        d[entry(d, i) + 1] = static_cast<u8>(t >> 8);
    };
    CHECK(bad([&](std::vector<u8>& d) { setType(d, 2, 0x102); }));  // no 0x24 table
    CHECK(bad([&](std::vector<u8>& d) { setType(d, 0, 0x102); }));  // no 0x21 table
    CHECK(!bad([&](std::vector<u8>& d) { setType(d, 4, 0x104); })); // another known type is fine
    CHECK(bad([&](std::vector<u8>& d) { d[16] = 0x79; }));          // not a zlib header
    CHECK(bad([&](std::vector<u8>& d) { d[18] = 7; }));             // a broken deflate block
    {                                                               // an entry that inflates past the cap (a zip bomb)
        const std::vector<u8> huge = mods::zlibStored(std::vector<u8>(kMaxEntryInflated + 1, 0));
        std::string e;
        // Build a save whose one record is that stream.
        std::vector<u8> s = {'S', 'R', 'S', 'C'};
        p16(s, 0x101);
        p32(s, 0);
        p32(s, 4);
        p16(s, 0);
        std::vector<std::pair<u16, std::vector<u8>>> parts = {{u16{0x21}, mods::zlibStored({1, 2, 3, 4, 5, 6, 7, 8})},
                                                              {u16{0x22}, mods::zlibStored({1, 2, 3, 4, 5, 6, 7, 8})},
                                                              {u16{0x24}, mods::zlibStored({1, 2, 3, 4, 5, 6, 7, 8})},
                                                              {u16{0x102}, huge}};
        std::vector<std::pair<u32, u32>> at;
        for (const auto& part : parts) {
            at.emplace_back(static_cast<u32>(s.size()), static_cast<u32>(part.second.size()));
            s.insert(s.end(), part.second.begin(), part.second.end());
        }
        w32(s, 6, static_cast<u32>(s.size()));
        for (size_t i = 0; i < parts.size(); ++i) {
            p16(s, parts[i].first);
            p16(s, static_cast<u32>(i));
            p16(s, 0);
            p32(s, at[i].first);
            p32(s, at[i].second);
        }
        CHECK(!checkSaveContainer(s, false, e));
    }
}

static void testSamples() {
    const char* dir = std::getenv("DRAKAN_SAVE_BUNDLE_SAMPLES");
    if (!dir || !*dir)
        return;
    size_t n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string ext = it->path().extension().string();
        if (!it->is_regular_file() || (ext != ".rsg" && ext != ".rlt"))
            continue;
        std::ifstream f(it->path(), std::ios::binary);
        std::vector<u8> d((std::istreambuf_iterator<char>(f)), {});
        std::string err;
        const bool ok = checkSaveContainer(d, ext == ".rsg", err);
        if (!ok)
            printf("  sample %s: %s\n", it->path().string().c_str(), err.c_str());
        CHECK(ok);
        ++n;
    }
    printf("  %zu sample saves checked\n", n);
}

int main() {
    testRoundTrip();
    testNames();
    testRefusals();
    testContainer();
    testSamples();
    printf("save_bundle_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
