#pragma once
// The dedicated server behind every front end (window, console, headless): owns the settings, the listener (transport
// + MatchServer) and the admin command layer. Every admin action is a console command line: the window's buttons post
// the same lines the console reads (post()), and run() / pump() execute them on the server thread, the only thread that
// touches MatchServer. Other threads read a copy of the state (snapshot()) and the log (logSince()), both taken under a
// mutex. Platform free (std + net); see docs/reference/netcode.md "Dedicated server".
#include "SaveStore.h"
#include "ServerSettings.h"

#include "net/MatchServer.h"
#include "net/ServerConfig.h"
#include "net/Transport.h"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace drakan::server {

// One console command: name, other names, syntax, a one line summary and the longer help of `help <command>`.
struct CommandInfo {
    const char* name;
    const char* aliases; // space separated, may be empty
    const char* usage;
    const char* summary;
    const char* details;
    const char* example;
};
const std::vector<CommandInfo>& serverCommands();
const CommandInfo* findCommand(const std::string& nameOrAlias);

// Splits a command line into words; double quotes keep spaces ("Big Bob"), \" is a quote inside them.
std::vector<std::string> splitCommandLine(const std::string& line);
// The line as the log may show it: the value of a secret setting (set password ...) is hidden.
std::string commandForLog(const std::string& line);

struct PlayerRow {
    net::PlayerId id = 0;
    std::string name;
    std::string team; // "-" in a free for all
    bool ready = false;
    bool alive = false;
    int32_t score = 0;
    uint16_t kills = 0, deaths = 0;
    uint16_t pingMs = net::kPingUnknown;
    bool host = false;       // has the delegated kick and results controls
    bool worldOwner = false; // co-op: owns the creatures of the level
};

// What the window shows; built on the server thread after every tick.
struct HostSnapshot {
    bool listening = false;
    std::string listenError; // why the last start failed
    uint16_t port = 0;
    std::vector<std::string> addresses; // what players type: "192.168.1.20:47800"
    uint64_t uptimeMs = 0;
    std::string phase;    // lobby / loading / playing / results / stopped
    std::string modeText; // "co-op", "deathmatch", ...
    std::string modeId;   // custom game mode id, "" = standard
    std::string level;
    std::string countdown; // "match starts in 3 s", "" = none
    size_t playerCount = 0;
    unsigned maxPlayers = 0;
    unsigned teamCount = 0;
    bool changesWaiting = false; // settings that apply when the lobby returns
    bool restartNeeded = false;  // settings that apply when the server starts again
    bool unsaved = false;        // settings differ from the settings file
    std::string configPath;
    std::vector<PlayerRow> players;
    // Choices for the window's pickers (built from the current maps files).
    std::vector<std::string> campaignLevels;
    struct MapChoice {
        std::string id, name, description;
        std::string level; // the level it is built on
        std::string game;  // "Drakan 1" / "Drakan 2" / ""
        std::string rules; // "air", "ground", "master" (Order of the Flame rules), "" = none
        uint32_t order = UINT32_MAX;
        bool dm = true, tdm = true;
        unsigned maxPlayers = 8;
        unsigned spawns = 0, pickups = 0;
        std::vector<std::string> modes; // custom mode ids it fits
    };
    std::vector<MapChoice> maps;
    struct ModeChoice {
        std::string id, name, description;
    };
    std::vector<ModeChoice> modes;
    // The co-op campaigns: the disc's first (id ""), then the campaign packs of the mods folder.
    struct CampaignChoice {
        std::string id, name, description, start, modId;
        std::vector<std::string> levels;
    };
    std::vector<CampaignChoice> campaigns;
    std::string campaign; // the running match's campaign id ("" = the disc's)
    // The packs of the mods folder (required = named by required-mods or the campaign's).
    struct ModChoice {
        std::string file, id, name, version, description, campaign, error;
        bool required = false;
    };
    std::vector<ModChoice> modPacks;
    struct CharacterChoice {
        uint16_t id = 0;
        std::string name;
        bool allowed = true;
    };
    std::vector<CharacterChoice> characters;
    std::vector<std::string> rotation; // map-rotation as map names, in order (empty = every map)
    std::vector<SaveInfo> saves;       // the co-op saves of the chosen campaign, newest first
    std::string launchSave;            // the save the next co-op match starts from ("" = from the level)
    std::string workDir;               // the server's working folder (relative paths in settings start here)
    std::vector<std::pair<std::string, std::string>> settings; // key, value (password shown as typed)
    // The window previews unsaved edits. Keep its choices in the same order as the next match and rotation.
    std::vector<std::string> levelOptions(const std::string& mode, const std::string& campaignId,
                                          const std::string& group, const std::string& teams,
                                          const std::vector<std::string>& mapRotation) const;
    uint64_t version = 0;
};

struct LogLine {
    uint64_t seq = 0;
    enum Kind { Info, Reply, Error, Echo } kind = Info;
    std::string text;
};

class ServerHost {
public:
    ServerHost();
    ~ServerHost();
    ServerHost(const ServerHost&) = delete;
    ServerHost& operator=(const ServerHost&) = delete;

    // ---- setup, before run() (main thread)
    // Loads a settings file (server.ini); errors are "<file>:<line>: message". Remembered for `save` / `load`.
    bool loadSettingsFile(const std::string& path, std::vector<std::string>& errors);
    void setConfigPath(const std::string& path) { configPath_ = path; }
    ServerSettings& settings() { return settings_; }
    // After settings() was changed directly (the console setup): reads the maps files and the mods folder again.
    void settingsChanged() { refreshCatalog(); }
    const std::string& configPath() const { return configPath_; }
    // Log lines also go to stdout (console and headless); the window turns this off when it has no console.
    void setEchoToStdout(bool on) { echo_ = on; }
    // Tests: a transport other than UDP (loopback) and a fixed clock.
    void setTransportFactory(std::function<std::unique_ptr<net::Transport>()> f) { transportFactory_ = std::move(f); }
    void setClock(std::function<uint64_t()> nowMs) { clock_ = std::move(nowMs); }
    // Opens the log file of the settings and starts the listener. False (and the reason logged) when it cannot.
    bool startServer();

    // ---- any thread
    void post(const std::string& commandLine);
    // Validate related edits together on the server thread. Setup saves and starts only after successful validation.
    using Changes = std::vector<std::pair<std::string, std::string>>;
    void postSettings(Changes changes, bool save = false, bool start = false);
    HostSnapshot snapshot() const;
    // Off for a server without a window: nobody reads the snapshot there, and each tick copies the whole catalogue.
    void setPublishSnapshot(bool on) { publishSnapshot_ = on; }
    std::vector<LogLine> logSince(uint64_t afterSeq) const;
    void requestQuit() { quit_ = true; }
    bool quitRequested() const { return quit_; }
    int exitCode() const { return exitCode_; }

    // ---- server thread
    // Runs until quit: pump() at the tick rate, then stops the listener (telling the players).
    void run();
    // One step: the queued commands, the match tick, countdown and status lines, the command file, the snapshot.
    void pump();
    // Runs one command line now and logs its reply (what post() lines end up in).
    void execute(const std::string& line);
    // Closes the listener, telling the players first. Returns how many were connected.
    size_t stopServer();
    bool listening() const { return server_ != nullptr; }
    const net::MatchServer* matchServer() const { return server_.get(); }

    // Log a line (console, log file, the window's log). Thread safe.
    void log(LogLine::Kind kind, const std::string& text);

private:
    uint64_t nowMs() const;
    uint64_t serverMs() const; // since the listener started
    bool buildConfig(const ServerSettings& s, net::DedicatedServerConfig& cfg, std::vector<std::string>* notes,
                     std::string& error) const;
    void openLogFile();
    void reply(const std::string& text) { log(LogLine::Reply, text); }
    void fail(const std::string& text) { log(LogLine::Error, text); }
    void refreshCatalog();
    void updateSnapshot();
    void applyWaitingSettings();
    void pollCommandFile();
    bool changeSetting(const std::string& key, const std::string& value, bool quiet = false);
    bool changeSettings(const std::vector<std::pair<std::string, std::string>>& changes, bool quiet = false);
    std::string statusText() const;
    std::string playerTable() const;
    net::PlayerId findPlayer(const std::string& text, std::string& error) const;
    std::string nextMapName() const;

    // commands
    void cmdHelp(const std::vector<std::string>& a);
    void cmdKick(const std::vector<std::string>& a);
    void cmdMode(const std::vector<std::string>& a);
    void cmdLevel(const std::vector<std::string>& a);
    void cmdGet(const std::vector<std::string>& a);
    bool cmdSave(const std::vector<std::string>& a);
    void cmdLoad(const std::vector<std::string>& a);
    void cmdServer(const std::vector<std::string>& a);
    void cmdResults(net::ResultsChoice c, const char* what);
    void cmdList(const std::string& what);
    void cmdCharacters(const std::vector<std::string>& a);
    void cmdRotation(const std::vector<std::string>& a);
    void cmdMods(const std::vector<std::string>& a);
    void cmdSaves(const std::vector<std::string>& a);
    void applyLiveSettings();
    void storeUpload(const net::UploadedSave& up);
    void checkLaunchSave();
    void refreshSaves();
    const std::vector<net::ServerModPack>& packsFor(const std::string& folder) const;
    SaveStore saveStore() const { return SaveStore(settings_.get("saves-folder")); }
    std::string
    chosenCampaign() const; // the campaign id the saves commands use (the running match's, else the setting)

    ServerSettings settings_;        // what the admin set (the window and `set` edit these)
    ServerSettings savedSettings_;   // as last loaded from / saved to the settings file
    ServerSettings runningSettings_; // what the listener was started with (restart keys)
    ServerSettings appliedSettings_; // what the match runs with (next-match keys as last applied)
    std::string launchSaveName_;     // `saves launch`: the co-op save the next match starts from
    std::string launchSaveCampaign_, launchSaveFolder_;
    mutable std::string modsFolderCached_;
    mutable std::vector<net::ServerModPack> modsCache_;
    mutable bool modsCacheValid_ = false;
    net::DedicatedServerConfig active_; // finalized config of the running listener
    std::string configPath_;
    bool changesWaiting_ = false;

    std::function<std::unique_ptr<net::Transport>()> transportFactory_;
    std::function<uint64_t()> clock_;
    uint64_t clockStart_ = 0;
    std::unique_ptr<net::Transport> transport_;
    std::unique_ptr<net::MatchServer> server_;
    uint64_t serverStartMs_ = 0;
    uint16_t listenPort_ = 0;
    std::string listenError_;

    uint64_t lastStatusPrintMs_ = 0;
    uint64_t lastCommandFilePollMs_ = 0;
    std::string commandFileWarning_; // the last refusal logged (once, not every second)
    int lastCountdownSec_ = -1;
    net::CountdownKind lastCountdownKind_ = net::CountdownKind::None;

    std::atomic<bool> quit_{false};
    std::atomic<bool> echo_{true};
    std::atomic<bool> publishSnapshot_{true};
    int exitCode_ = 0;

    mutable std::mutex queueMutex_;
    struct Request {
        std::string command;
        Changes changes;
        bool save = false, start = false;
    };
    std::vector<Request> queue_;

    mutable std::mutex logMutex_;
    std::deque<LogLine> log_;
    uint64_t logSeq_ = 0;
    FILE* logFile_ = nullptr;
    std::string logFilePath_;

    mutable std::mutex snapMutex_;
    HostSnapshot snap_;
    HostSnapshot catalog_; // campaignLevels / maps / modes of the current settings
    std::vector<std::string> addresses_;
};

// Status words for the console and the window.
const char* phaseText(net::MatchPhase p);
const char* modeText(net::MatchMode m);
// This PC's IPv4 addresses players can type (not loopback), or `bind` when set.
std::vector<std::string> localAddresses(const std::string& bind);

} // namespace drakan::server
