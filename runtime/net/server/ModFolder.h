#pragma once
// The dedicated server's view of a mods folder: for each pack (a .zip or a folder) only its manifest (mod.toml or
// mod.json, at most kMaxManifestBytes) is read, to list the pack and the co-op campaign it adds. An explicit maps
// setting can also load the pack's multiplayer definitions. Nothing is extracted or run.
#include "net/ServerConfig.h"

#include <cstddef>
#include <string>
#include <vector>

namespace drakan::server {

constexpr size_t kMaxManifestBytes = 64 * 1024;
constexpr size_t kMaxModPacks = 256; // packs listed from one folder

// The packs in `folder` (sorted by file name). A pack whose manifest cannot be read is listed with `error` set.
std::vector<net::ServerModPack> scanModFolder(const std::string& folder);

// Read only the manifest and direct maps/*.ini entries of a pack explicitly selected by the administrator.
bool readMapPack(const std::string& path, std::vector<net::MapDefinitions>& maps, std::string& error);

} // namespace drakan::server
