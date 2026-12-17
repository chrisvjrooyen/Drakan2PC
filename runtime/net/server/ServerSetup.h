#pragma once
// The dedicated server's first-time setup, shared by the window and the text console: what the player's game folder
// offers (its disc image, mods folder and map pack), which disc an image is (only SYSTEM.CNF is read), and the
// settings the setup's answers become. Until `setup-done` is yes the window and an interactive console run the setup
// instead of starting the server. Platform free.
#include "ServerSettings.h"

#include "net/ServerConfig.h"

#include <iosfwd>
#include <string>
#include <utility>
#include <vector>

namespace drakan::server {

// True when the window or an interactive console must run the setup before starting the server.
bool setupNeeded(const ServerSettings& s);

// What a Drakan PC game folder (the one with drakan.exe) offers the server.
struct GameFolderInfo {
    bool found = false;                   // the folder has drakan.exe or drakan.ini
    std::string error;                    // why not
    std::string iso;                      // drakan.ini `iso`, else a Drakan*.iso beside it or in a parent folder
    std::string modsFolder;               // <folder>/mods when it exists
    std::string mapPack;                  // <folder>/mp_maps.ini when it exists (the player's own maps)
    std::vector<std::string> enabledMods; // pack ids turned on in <folder>/mods/mods.ini
};
GameFolderInfo scanGameFolder(const std::string& folder);

// Which known disc an image is, from its SYSTEM.CNF BOOT2 line.
struct DiscInfo {
    const net::KnownDiscProfile* profile = nullptr; // null = not a disc the PC port knows (see `error`)
    std::string boot;                               // the BOOT2 file name read ("SCES_500.06")
    std::string error;
};
DiscInfo detectDisc(const std::string& isoPath);
// SYSTEM.CNF text -> the BOOT2 file name ("cdrom0:\SCES_500.06;1" -> "SCES_500.06"); empty when there is none.
std::string bootFileFromSystemCnf(const std::string& text);

// The setup's answers.
struct SetupChoices {
    std::string gameFolder, iso, modsFolder;
    std::vector<std::string> mapPacks;
    std::string profile; // "" = any disc, else a known disc id or a hash
    std::vector<std::string> requiredMods, shownMods;
    std::string name, port, mode, password;
};
// The answers as settings, in an order `set` accepts one by one (mods-folder before required-mods), ending with
// setup-done = yes.
std::vector<std::pair<std::string, std::string>> setupSettings(const SetupChoices& c);
// The answers a setup starts from: the current settings, plus what the game folder offers where they are empty.
SetupChoices setupDefaults(const ServerSettings& s);
// Fills what `info` offers into `c` (the disc image, mods folder and map pack), keeping what was already chosen unless
// `replace`.
void applyGameFolder(SetupChoices& c, const GameFolderInfo& info, bool replace);

// The text console's setup: asks each question on `out`, reads the answers from `in` (Enter keeps the value shown) and
// sets them in `s`. False when the input ended or the admin typed `quit` (nothing is changed then).
bool runConsoleSetup(ServerSettings& s, std::istream& in, std::ostream& out);

} // namespace drakan::server
