// One-time changes of old defaults in drakan.ini (drakan_config.cpp revise()). DRAKAN_INI names the file; the argument
// picks the case, because the file is read once per process.
#include "drakan_config.h"

#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

namespace {
void write(const std::string& text) {
    std::ofstream(drakan_cfg::iniPath(), std::ios::binary | std::ios::trunc) << text;
}
std::string read() {
    std::ifstream f(drakan_cfg::iniPath(), std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
bool has(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string which = argv[1];
    std::string expected = "auto";
    if (which == "old") { // written by an older build; the same key in another section is not ours
        write("[other]\r\nvertex_processing = cpu\r\n[video]\r\nvsync = 0\r\nvertex_processing = cpu\r\n[audio]\r\n");
    } else if (which == "chosen") { // set by the player after the change
        write("[general]\nsettings_revision = 1\n[video]\nvertex_processing = cpu\n");
        expected = "cpu";
    } else if (which == "gpu") {
        write("[video]\nvertex_processing = gpu\n");
        expected = "gpu";
    } else {
        assert(which == "fresh");
        write("");
    }
    assert(drakan_cfg::getString("video", "vertex_processing", nullptr, "none") == expected);
    const std::string after = read();
    assert(has(after, "settings_revision = 1"));
    if (which == "old") {
        assert(has(after, "[other]\r\nvertex_processing = cpu\r\n"));
        assert(has(after, "vsync = 0\r\nvertex_processing = auto\r\n[audio]"));
    } else
        assert(has(after, ("vertex_processing = " + expected).c_str()));
}
