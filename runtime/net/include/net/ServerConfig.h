#pragma once
// drakan_server's settings: the command line options and the server.ini file share one set of keys ("port",
// "max-players", ...: the long option without its dashes), parsed here into the MatchServer options so the dedicated
// server's main stays a thin loop and the rules are testable. See docs/reference/netcode.md "Dedicated server".
#include "net/MatchServer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace drakan::net {

// A mod pack the dedicated server found in its mods folder: only the manifest's text was read (ServerHost, never the
// pack's content). A pack with `campaign` set is a co-op campaign the server can run.
struct ServerModPack {
    std::string file; // the zip or folder name in the mods folder
    std::string id, name, version, description;
    std::string campaign, campaignName, campaignStart, campaignDescription; // campaign packs only
    std::vector<std::string> levels;                                        // the pack's `levels` (level titles)
    std::string error;                                                      // why the manifest could not be read
};

struct DedicatedServerConfig {
    ServerOptions options;   // the PvP tuning, auto start at 2 players, start when everybody is ready
    uint16_t port = 0;       // 0 = basePort() (47800, or DRAKAN_MP_PORT)
    std::string bindAddress; // IPv4 address to listen on; empty = every interface
    unsigned tickRate = 30;  // server ticks per second
    std::string gameMode;    // custom game mode id ([mode <id>])
    unsigned statusSec = 0;  // print the player table every N seconds (0 = off)
    bool startCountdownGiven = false;
    std::vector<std::string> mapFiles; // extra multiplayer map / mode definitions (mp_maps.ini format)
    std::string logFile;               // also append the console output here (empty = stdout only)
    // Admin commands for a server without a console (a service): lines appended to this file are run as console
    // commands, then the file is emptied (empty = off). Local only: whoever may write the file administers the server.
    std::string commandFile;
    bool startEmpty = false;              // start the first match when the server starts, with nobody connected
    std::vector<std::string> mapRotation; // `map-rotation`: the allowed maps in order (empty = every map that fits)
    OotfArenaRules arenaGroup = OotfArenaRules::None; // optional imported arena rules and rotation
    std::string modsFolder = "mods";                  // where the mod packs (and campaigns) are looked for
    std::string savesFolder = "saves";                // where the server keeps co-op saves (ServerOptions::serverSaves)
    unsigned savesMax = 50;                           // saves kept per campaign (the oldest go first)
    // The packs found in modsFolder (filled by the caller before finalizeServerConfig, which takes the campaign's pack
    // and checks required-mods against it).
    std::vector<ServerModPack> modPacks;
};

// The game discs the PC port builds from (scripts/buildtool/regions.json, kept in step by
// scripts/tests/test_server_disc_profiles.py). Players report profileHash(serial, saveId); `profile-hash` takes the id
// ("pal"), "any" / empty, or the hash in hex.
struct KnownDiscProfile {
    const char* id;     // "pal", "usa"
    const char* label;  // "PAL (Europe) SCES-500.06"
    const char* boot;   // SYSTEM.CNF BOOT2 file name ("SCES_500.06")
    const char* serial; // "SCES-50006"
    const char* saveId; // "BESCES-50006"
};
const std::vector<KnownDiscProfile>& knownDiscProfiles();
// FNV-1a 64 of "<serial>|<saveId>" (never 0): the hash the game sends in its hello (hle::mods::profileHash).
uint64_t discProfileHash(const std::string& serial, const std::string& saveId);
// The known disc with this id (any case) or hash; null when none.
const KnownDiscProfile* findKnownDiscProfile(const std::string& idOrHex);

// The campaign ids a co-op server accepts for the disc's own campaign.
bool isDiscCampaign(const std::string& id);

// The defaults of a dedicated server before any setting is applied.
DedicatedServerConfig defaultDedicatedServerConfig();

// Keys that are plain switches on the command line (`--host-kick`); in server.ini they take a yes / no value.
bool serverSettingIsSwitch(const std::string& key);

// Applies one setting. `key` is the option name without dashes ("max-players"; '_' is accepted for '-'). An empty value
// keeps the current setting (server.ini can list a key with nothing after '='). False and `error` set when the key is
// unknown or the value is out of range.
bool applyServerSetting(DedicatedServerConfig& cfg, const std::string& key, const std::string& value,
                        std::string& error);

// Applies a server.ini text: `key = value` lines; lines starting with '#' or ';' and [section] headers are skipped; a
// value may be put in double quotes to keep spaces at its ends. Errors are "<origin>:<line>: message"; a bad line is
// skipped and the others still apply. True when there was no error.
bool applyServerConfigText(DedicatedServerConfig& cfg, const std::string& text, const std::string& origin,
                           std::vector<std::string>& errors);

// One extra map definitions text (the contents of a `maps` file).
struct MapDefinitions {
    std::string origin;
    std::string text;
    std::string packId{};      // an explicitly selected mod pack, empty for a standalone ini
    std::string defaultGame{}; // the pack's game tag when its maps omit it
};

// Resolves what the settings imply once all are in: the multiplayer map and mode catalogs (built in plus `maps`), the
// custom game mode, and the level.
//  * Co-op: the level must be a campaign level (resolveCampaignLevel: "1A", "Surdana" or the full name; none given =
//    the first level). A name that is not a disc level is kept with a note (a mod pack's level every player must have);
//    a multiplayer arena is refused.
//  * Deathmatch / team deathmatch: a multiplayer map name or id gives the arena (spawns, pickups, rotation start); no
//    level = the first map of the catalog that fits the mode.
// `notes` receives lines to print (catalog errors, the chosen map). False and `error` set when the server cannot run.
bool finalizeServerConfig(DedicatedServerConfig& cfg, const std::vector<MapDefinitions>& extraMaps,
                          std::vector<std::string>& notes, std::string& error);

} // namespace drakan::net
