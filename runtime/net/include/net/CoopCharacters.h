#pragma once
// The co-op characters players may pick in the lobby: wire id (the NPC class id, 0 = Rynn) and the name the lobby and
// the dedicated server show. The one list both sides use: the game's roster (drakan_coop_character::roster()) takes its
// ids and order from here, and the dedicated server (which has no disc) its names for `allowed-characters`.
#include <cstdint>
#include <string>
#include <vector>

namespace drakan::net {

struct CoopCharacter {
    uint16_t id = 0;  // NPC class id, 0 = Rynn
    const char* name; // as the lobby shows it
};

// Rynn first, then the selectable stand-in characters, in lobby order.
const std::vector<CoopCharacter>& coopCharacters();
// The character `text` names: its name (case and spaces at the ends ignored) or its id in hex ("e88", "0xe88"). False
// when nothing matches.
bool findCoopCharacter(const std::string& text, uint16_t& id);
// The name of `id` ("character e88" for an id not in the list).
std::string coopCharacterName(uint16_t id);

} // namespace drakan::net
