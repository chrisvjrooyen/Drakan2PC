#pragma once
// The disc's campaign levels by their engine names (what a co-op match's MatchConfig.level carries and the game's New
// Game loads), and a lenient lookup for admins typing them into drakan_server / server.ini.
#include <string>
#include <vector>

namespace drakan::net {

// "Level 1A - Surdana" .. "Level 8 - Stratos", in campaign order.
const std::vector<std::string>& campaignLevels();

// The co-op starting level of a dedicated server that names none: the first campaign level.
const std::string& defaultCoopLevel();

// The campaign level `text` names: the full name, its code ("1A", "level 4b"), or the place ("Surdana",
// "northern tundra"), case and surrounding spaces ignored. Empty when nothing or more than one level matches ("6" is
// both Valley of the Fallen and Transition to Desert).
std::string resolveCampaignLevel(const std::string& text);

} // namespace drakan::net
