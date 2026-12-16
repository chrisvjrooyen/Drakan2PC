#pragma once
// The dedicated server's view of a mods folder: for each pack (a .zip or a folder) only its manifest (mod.toml or
// mod.json, at most kMaxManifestBytes) is read, to list the pack and the co-op campaign it adds. Nothing else of a pack
// is read, extracted or run. Platform free.
#include "net/ServerConfig.h"

#include <cstddef>
#include <string>
#include <vector>

namespace drakan::server {

constexpr size_t kMaxManifestBytes = 64 * 1024;
constexpr size_t kMaxModPacks = 256; // packs listed from one folder

// The packs in `folder` (sorted by file name). A pack whose manifest cannot be read is listed with `error` set.
std::vector<net::ServerModPack> scanModFolder(const std::string& folder);

} // namespace drakan::server
