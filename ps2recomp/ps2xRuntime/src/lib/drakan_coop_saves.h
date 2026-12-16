// Co-op saves kept by a dedicated server (docs/reference/netcode.md "Co-op saves on the server"), the game side.
//
// Upload: the co-op world owner joined to a dedicated server (not hosting) writes a save into a slot (a manual save,
// F5, the save offered at a level exit). The save write hook notes the slot folder on the EE thread; the network
// thread, a moment after the last write and with no save or load running, reads that slot's files (only the names a
// slot holds, hle/SaveBundle.h), packs them and hands them to MatchClient::uploadSave.
//
// Launch: when the server starts a co-op match from a kept save it sends the bundle to the world owner. The network
// thread checks it (hle::saves::unpack against the levels this game knows, the save's level must be the match's) and
// keeps it; the title thread then switches to the server card (drakan_game::useServerCard) and writes the files into
// its slot kSlot only, and the title loads that slot through Continue (the native Load Game path), instead of the New
// Game the others start.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace drakan_coop_saves {

constexpr int kSlot = 1; // the slot of the server card a launched save goes into

// Subscribes the save write hook (call once, after drakan_lifecycle::install).
void install();

// Net thread: notes save writes only while on (the world owner of a co-op match on a dedicated server, playing).
// Turning it off forgets a save not yet read.
void setUploading(bool on);

struct Upload {
    std::string level; // the level the save is in (full title)
    std::string label; // "Quicksave", "Save slot 3"
    std::vector<uint8_t> blob;
};
// Net thread: the noted save once its writes have settled, read and packed (`levels`: the level titles this game
// knows). False when nothing is due or the slot could not be packed (logged).
bool takeUpload(const std::vector<std::string>& levels, Upload& out);

// Net thread: a save the server sent for the match about to start. Kept for installLaunchSave when every check passes;
// false with `err` (the player-facing reason) otherwise.
bool acceptLaunchSave(const std::vector<uint8_t>& blob, const std::string& matchLevel,
                      const std::vector<std::string>& levels, std::string& err);
bool haveLaunchSave();
void dropLaunchSave();
// Title thread, with the server card in use: writes the kept save into slot kSlot of it (its old files removed first;
// nothing outside that folder is written) and forgets it. Returns kSlot, or 0 with `err`.
int installLaunchSave(std::string& err);

} // namespace drakan_coop_saves
