#include "net/CoopCharacters.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace drakan::net {

namespace {

std::string lowerTrimmed(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    std::string out;
    for (size_t i = b; i < e; ++i)
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    return out;
}

} // namespace

const std::vector<CoopCharacter>& coopCharacters() {
    // The ids are the game's curated roster (analysis/scripts/coop_character_roster.py picks them); the game drops an
    // id its disc tables do not know.
    static const std::vector<CoopCharacter> kList = {
        {0x0000, "Rynn"},
        {0x0e88, "Northmen Archer"},
        {0x0ee7, "Male Villager"},
        {0x16bf, "Monk"},
        {0x1626, "Blacksmith"},
        {0x1642, "Denman"},
        {0x1643, "Zola Dane"},
        {0x16c0, "Monk Boss"},
        {0x166a, "Ranwulf"},
        {0x16e1, "Guard"},
        {0x16ec, "Captain"},
        {0x177d, "Sevoth"},
        {0x177f, "Nichols The Bold"},
        {0x1797, "Atlus"},
        {0x1798, "Capn Serris"},
    };
    return kList;
}

bool findCoopCharacter(const std::string& text, uint16_t& id) {
    const std::string want = lowerTrimmed(text);
    if (want.empty())
        return false;
    for (const CoopCharacter& c : coopCharacters())
        if (lowerTrimmed(c.name) == want) {
            id = c.id;
            return true;
        }
    const char* s = want.c_str();
    if (want.rfind("0x", 0) == 0)
        s += 2;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s, &end, 16);
    if (end == s || *end != '\0' || v > 0xffff)
        return false;
    for (const CoopCharacter& c : coopCharacters())
        if (c.id == v) {
            id = c.id;
            return true;
        }
    return false;
}

std::string coopCharacterName(uint16_t id) {
    for (const CoopCharacter& c : coopCharacters())
        if (c.id == id)
            return c.name;
    char buf[32];
    std::snprintf(buf, sizeof buf, "character %x", id);
    return buf;
}

} // namespace drakan::net
