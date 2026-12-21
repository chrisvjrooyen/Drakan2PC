#pragma once

#include <string>
#include <vector>

namespace drakan::common {

// Playable disc levels in campaign order. The exit named "Transition to Desert" has no level file.
inline const std::vector<std::string>& discCampaignLevels() {
    static const std::vector<std::string> levels = {"Level 1A - Surdana",
                                                    "Level 1B - Kragmor",
                                                    "Level 1C - Catacombs",
                                                    "Level 1D - City of the Damned",
                                                    "Level 1E - Inquisitor's Lair",
                                                    "Level 2 - Shadowmire",
                                                    "Level 3A - Andrellian Isles",
                                                    "Level 3B - Crystal Mine",
                                                    "Level 4A - Ravenshold",
                                                    "Level 4B - Northern Tundra",
                                                    "Level 5 - Shiverbane",
                                                    "Level 6 - Valley of the Fallen",
                                                    "Level 8 - Stratos"};
    return levels;
}

} // namespace drakan::common
