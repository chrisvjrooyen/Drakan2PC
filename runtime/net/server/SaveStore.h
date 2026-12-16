#pragma once
// The co-op saves a dedicated server keeps (`server-saves`): <saves folder>/<campaign>/<name>.dsave, a short text
// header (campaign, level, label, date, players, size) and the save as the game sent it, opaque bytes the server never
// looks into. Names are made by the server or typed by the admin and kept to [A-Za-z0-9 _-]; every file stays inside
// the saves folder (no links, no reparse points, no path from the network). Platform free apart from the file checks.
#include <cstdint>
#include <string>
#include <vector>

namespace drakan::server {

constexpr size_t kMaxSaveNameLength = 48;
constexpr size_t kMaxSaveHeaderBytes = 4096;
constexpr size_t kMaxSavesListed = 1000;

struct SaveInfo {
    std::string name;     // file name without .dsave
    std::string campaign; // the campaign folder ("drakan" = the disc's)
    std::string level, label, date, players;
    uint64_t bytes = 0; // the save data
};

// The folder name of a campaign id ("" = the disc's campaign: "drakan").
std::string campaignFolder(const std::string& campaignId);
// A save name the admin typed is usable: 1..kMaxSaveNameLength of letters, digits, ' ', '_' and '-' (not all spaces).
bool validSaveName(const std::string& name);

class SaveStore {
public:
    // `root` = the saves folder setting (relative to the server's working folder or absolute).
    explicit SaveStore(std::string root) : root_(std::move(root)) {}

    // The saves of one campaign, newest first.
    std::vector<SaveInfo> list(const std::string& campaignId, std::string& error) const;
    // Stores an uploaded save under a new name made from the date and the level; keeps at most `keep` of these
    // automatically named saves of the campaign (the oldest go; saves the admin renamed or imported and `protect`, the
    // save the next match starts from, always stay). `name` = the new save's name.
    bool store(const std::string& campaignId, const std::string& level, const std::string& label,
               const std::string& players, const std::vector<uint8_t>& data, unsigned keep, std::string& name,
               std::string& error, const std::string& protect = {}) const;
    // The save data and its header.
    bool read(const std::string& campaignId, const std::string& name, std::vector<uint8_t>& data, SaveInfo& info,
              std::string& error) const;
    bool remove(const std::string& campaignId, const std::string& name, std::string& error) const;
    bool rename(const std::string& campaignId, const std::string& name, const std::string& newName,
                std::string& error) const;
    // Copies a .dsave file from anywhere on this PC (the admin picked it) into the campaign's folder.
    bool import(const std::string& campaignId, const std::string& file, unsigned keep, std::string& name,
                std::string& error) const;

private:
    // The campaign's folder, created (owner only on Linux) when `create`; empty and `error` set when it is unsafe.
    std::string folder(const std::string& campaignId, bool create, std::string& error) const;
    bool write(const std::string& dir, const std::string& name, const SaveInfo& info, const std::vector<uint8_t>& data,
               std::string& error) const;
    void prune(const std::string& campaignId, unsigned keep, const std::string& protect) const;

    std::string root_;
};

} // namespace drakan::server
