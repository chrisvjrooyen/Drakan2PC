#include "net/CampaignLevels.h"

#include "common/DiscLevels.h"

#include <algorithm>
#include <cctype>

namespace drakan::net {

namespace {

std::string lowerTrimmed(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    std::string out = s.substr(b, e - b);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

} // namespace

const std::vector<std::string>& campaignLevels() {
    return common::discCampaignLevels();
}

const std::string& defaultCoopLevel() {
    return campaignLevels().front();
}

std::string resolveCampaignLevel(const std::string& text) {
    std::string want = lowerTrimmed(text);
    if (want.empty())
        return {};
    if (want.rfind("level ", 0) == 0 && want.find(" - ") == std::string::npos)
        want = lowerTrimmed(want.substr(6)); // "level 4b" -> "4b"
    std::string found;
    int matches = 0;
    for (const std::string& name : campaignLevels()) {
        const std::string n = lowerTrimmed(name);
        if (n == want)
            return name; // the exact name always wins
        const size_t dash = n.find(" - ");
        const std::string code = n.substr(6, dash - 6); // "Level " .. " - "
        const std::string place = n.substr(dash + 3);
        if (want == code || want == place) {
            found = name;
            ++matches;
        }
    }
    return matches == 1 ? found : std::string();
}

} // namespace drakan::net
