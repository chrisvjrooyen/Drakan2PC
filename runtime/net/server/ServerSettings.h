#pragma once
// The dedicated server's settings as the admin sees them: every server.ini key with its label, help, default and when a
// change takes effect, the text values the window and the console `set` / `get` edit, and server.ini load / save that
// keeps the file's comments. Turning the values into MatchServer options is ServerConfig's job (net/ServerConfig.h).
#include "net/ServerConfig.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace drakan::server {

// When a changed setting takes effect on a running server.
enum class SettingApply {
    Now,       // at once, also during a match (limits, password, slots, allowed characters and mods, admin settings)
    NextMatch, // in the lobby: at once when the lobby is showing, else when the current match is over
    Restart,   // when the server is started again (Stop / Start, or `server restart`)
};

enum class SettingKind {
    Theme, // the local Windows server window only
    Text,
    Secret,
    Number,
    Decimal,
    Switch,
    Mode,
    ArenaGroup,
    Level,
    GameMode,
    File,          // a file path (the window has a Browse button)
    Folder,        // a folder path (Browse picks a folder)
    MapList,       // comma separated multiplayer maps (map-rotation)
    CharacterList, // comma separated co-op characters (allowed-characters)
    ModList,       // comma separated mod packs (required-mods: ids, mods: names); the window lists the packs
    DiscProfile,   // profile-hash: any, a known disc id (pal, usa) or a hash in hex; the window has a dropdown
    Campaign,      // a campaign id (campaign)
};

struct SettingInfo {
    const char* key;   // server.ini key and command line option without the dashes
    const char* label; // window label
    const char* group; // window section / server.ini heading
    SettingKind kind;
    SettingApply apply;
    const char* defaultValue; // what an empty value means
    const char* help;         // one or two sentences, also the server.ini comment
};

// Every setting, in server.ini order.
const std::vector<SettingInfo>& serverSettings();
// The setting `key` names (dashes, '_' and case as applyServerSetting accepts them); null when unknown.
const SettingInfo* findSetting(const std::string& key);
const char* applyText(SettingApply a); // "now", "next match", "restart"

class ServerSettings {
public:
    // The value of a setting as text (`maps`: the files joined with ", "); the default when it was never set.
    std::string get(const std::string& key) const;
    // Sets a value without checking it against the others (ServerHost builds the whole config to check). `maps` takes
    // a comma separated list. False and `error` when the key is unknown or the value has a line break.
    bool set(const std::string& key, const std::string& value, std::string& error);
    // Command-line options override the file. Each --maps contributes one path, in argument order.
    bool applyCommandLine(const std::vector<std::pair<std::string, std::string>>& options, std::string& error);
    bool isSet(const std::string& key) const;
    const std::vector<std::string>& mapFiles() const { return maps_; }

    // server.ini text: replaces every value (keys not in the text keep theirs). Errors as applyServerConfigText.
    bool loadText(const std::string& text, const std::string& origin, std::vector<std::string>& errors);
    // server.ini text with the current values: `original` (the file as it was) keeps its comments, order and unknown
    // lines; a key missing from it is added at the end. An empty `original` gives a commented file of every setting.
    std::string saveText(const std::string& original) const;

    // The DedicatedServerConfig these values give, finalized (map and mode catalogs, the level). `readFile` reads the
    // `maps` files. False and `error` when the server could not run with them.
    using ReadFile = std::function<bool(const std::string& path, std::string& text)>;
    // The admin pickers and match construction use the same definitions and override order.
    bool readMaps(const ReadFile& readFile, std::vector<net::MapDefinitions>& extra, std::string& error) const;
    // `scanMods` lists the packs of the mods folder (campaigns, required mods); none = no packs.
    using ScanMods = std::function<std::vector<net::ServerModPack>(const std::string& folder)>;
    bool build(net::DedicatedServerConfig& cfg, const ReadFile& readFile, std::vector<std::string>& notes,
               std::string& error, const ScanMods& scanMods = {}) const;

private:
    std::map<std::string, std::string> values_; // set keys (normalized) -> value; maps lives in maps_
    std::vector<std::string> maps_;
};

// The ini value as written to server.ini (quoted when it has spaces at its ends).
std::string iniValue(const std::string& value);

} // namespace drakan::server
