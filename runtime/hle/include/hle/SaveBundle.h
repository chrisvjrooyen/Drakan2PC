// A co-op save slot as one blob (docs/reference/netcode.md "Co-op saves on the server"). The co-op world owner packs
// the files of the memory card slot it just saved into (`<card>/<saveId>Slot<n>/`) and uploads them to a dedicated
// server; the server keeps the bytes without looking inside and sends them back when an admin launches the save, and
// the world owner's game unpacks them into its server card and loads them through the native Load Game path.
//
// The blob that comes back is untrusted: the game checks it before a single byte reaches the disk.
//  * container: magic, a file count of 1..kMaxFiles, every size inside the blob, nothing after the last file, at most
//    kMaxBytes in all;
//  * names: only what a save slot holds: `<level>.rsg` (exactly one, the save), `<level>.rlt` (the levels left
//    earlier), their pack records `<level>.rsg.mods` / `<level>.rlt.mods`, and `icon.sys`. `<level>` must name a level
//    the game knows (the game cuts long titles: ruleLevelMatches). No path separators, no "..", no drive or device
//    names, no control characters, each name once (case ignored);
//  * contents: `.rsg` / `.rlt` are SRSC containers of the shape the game writes (checkSaveContainer); a record is short
//    text; `icon.sys` has its fixed size and magic.
// Std-only, no file access: the caller reads and writes the slot folder.
#pragma once
#include "Interfaces.h"
#include <string>
#include <vector>

namespace hle::saves {

constexpr size_t kMaxBytes = 4u << 20;           // one bundle (the server's limit for a save, net kMaxSaveBytes)
constexpr size_t kMaxFiles = 64;                 // a slot holds one save, one state per level left and their records
constexpr size_t kMaxNameLength = 80;            // "<level title>.rlt.mods"
constexpr size_t kMaxSaveFileBytes = 1u << 20;   // one .rsg / .rlt (the game's are at most about 250 KiB)
constexpr size_t kMaxRecordBytes = 4096;         // one .mods record (a few pack sections)
constexpr size_t kIconSysBytes = 964;            // the PS2 icon.sys, always this size
constexpr size_t kMaxEntries = 4096;             // SRSC index entries in one save (the game's reach about 1,000)
constexpr size_t kMaxEntryInflated = 256u << 10; // one entry inflated (the game's reach about 50 KiB)
constexpr size_t kMaxInflatedTotal = 8u << 20;   // all entries of one file inflated

enum class FileKind { None, Save, LevelState, Record, Icon };

struct File {
    std::string name; // the file name inside the slot folder, no path
    std::vector<u8> data;
};

// What kind of slot file `name` is, by its name alone, and its level stem ("Level 1A - Surdana"; empty for icon.sys).
// None for a name that is not one a slot holds or is unsafe as a file name (see above).
FileKind classifyName(const std::string& name, std::string* stem = nullptr);

// True when the stem a save file carries names `level` (exact, or the game's cut of a long title).
bool stemNamesLevel(const std::string& stem, const std::string& level);

// The SRSC shape of a save or level state the game wrote: "SRSC" version 0x101, the index inside the file, every entry
// of a known type inside the data region, entries not overlapping, each a zlib stream that inflates within the caps,
// one 0x21, 0x22 and 0x24 table each, a 0x23 only in a save. False with `err` otherwise.
bool checkSaveContainer(const std::vector<u8>& data, bool save, std::string& err);

// One file: its name (classifyName, the stem a level of `levels`), size limits and contents as above.
bool checkFile(const File& file, const std::vector<std::string>& levels, std::string& err);

// The bundle of `files` (names and sizes are checked, contents are not: the packer reads them from the game's own
// card). False with `err` and `out` empty when a name is not a slot file, a name repeats, or it would be too large.
bool pack(const std::vector<File>& files, std::vector<u8>& out, std::string& err);

// The files of a received bundle, each checked with checkFile against `levels`, exactly one save among them; `saveStem`
// is the save's level stem. False with `err` and `out` empty on the first problem.
bool unpack(const std::vector<u8>& blob, const std::vector<std::string>& levels, std::vector<File>& out,
            std::string& saveStem, std::string& err);

} // namespace hle::saves
