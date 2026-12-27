// Unit tests for the settings library core (ini round trips, bindings editing). No ImGui, no window.
//   settings_test [path\to\real\drakan_input.ini] [path\to\real\drakan.ini]
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>

#include "settings/Apply.h"
#include "settings/Bindings.h"
#include "settings/Store.h"

#include "input/IniSchema.h"

using namespace dsettings;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                                                   \
        }                                                                                                              \
    } while (0)
static std::string toS(const std::string& s) {
    return s;
}
static std::string toS(const char* s) {
    return s;
}
template <class T, class = std::enable_if_t<std::is_arithmetic_v<T>>>
static std::string toS(T v) {
    return std::to_string(v);
}
#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!((a) == (b))) {                                                                                           \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d  %s == %s\n   got: [%s]\n", __FILE__, __LINE__, #a, #b, toS(a).c_str());           \
        }                                                                                                              \
    } while (0)

static bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}
static size_t countOf(const std::string& s, const std::string& sub) {
    size_t n = 0, p = 0;
    while ((p = s.find(sub, p)) != std::string::npos) {
        ++n;
        p += sub.size();
    }
    return n;
}

static const char* kDrakanIni =
    "; drakan.ini - Drakan port settings. Environment variables (named in the comments) override these values.\r\n"
    "[general]\r\n"
    "; auto-dismiss the memory card warning\r\n"
    "skip_memcard_warning = 1\r\n"
    "elf = C:\\Games\\SCES_500.06 ; my path\r\n"
    "\r\n"
    "[video]\r\n"
    "; 4:3 (original), 16:9 (stretched)\r\n"
    "renderer = d3d11\r\n"
    "scale = auto\r\n"
    "aspect = 4:3\r\n"
    "window_width = 1280\r\n"
    "window_height = 960\r\n"
    "fullscreen = 0\r\n"
    "vsync = 1   ; keep\r\n"
    "filter = game\r\n"
    "\r\n"
    "[audio]\r\n"
    "enabled = 1\r\n"
    "volume = 100\r\n"
    "device = Speakers (Realtek #2)\r\n"
    "\r\n"
    "[other_module]\r\n"
    "mystery = 42  # keep me\r\n";

static const char* kInputIni = "; my input file\n"
                               "[general]\n"
                               "capture_mouse = 1          ; hide cursor\n"
                               "look_mode = direct\n"
                               "toggle_key = F10\n"
                               "\n"
                               "[mouse]\n"
                               "sensitivity_x = 0.0020     ; radians per count\n"
                               "sensitivity_y = 0.0020\n"
                               "invert_y = 0\n"
                               "custom_key = hello         # unknown keys survive\n"
                               "\n"
                               "[bindings]\n"
                               "; movement\n"
                               "W = LSTICK_UP\n"
                               "SPACE = TRIANGLE           ; Jump\n"
                               "LCONTROL = CROSS\n"
                               "C = CROSS\n"
                               "MOUSE1 = SQUARE\n"
                               "ESC = START\n"
                               "; weapon slots\n"
                               "1 = ACT:0x02\n"
                               "\n"
                               "[menu_bindings]\n"
                               "ENTER = CROSS\n"
                               "ESC = START | CIRCLE       ; back and resume\n"
                               "\n"
                               "[unknown_section]\n"
                               "keep = me\n";

static void testIniDoc() {
    // identity
    for (const char* t : {kDrakanIni, kInputIni, "", "[a]\nk=v", "\xEF\xBB\xBF[a]\r\nk = v\r\n", "k = v\n\n\n"}) {
        IniDoc d = IniDoc::parse(t, ";#");
        CHECK(d.serialize() == t);
    }
    IniDoc d = IniDoc::parse(kDrakanIni, ";");
    CHECK_EQ(d.get("video", "scale"), "auto");
    CHECK_EQ(d.get("VIDEO", "Scale"), "auto");                   // case insensitive
    CHECK_EQ(d.get("general", "elf"), "C:\\Games\\SCES_500.06"); // trailing comment stripped
    CHECK_EQ(d.get("audio", "device"), "Speakers (Realtek #2)"); // '#' is not a comment in drakan.ini
    CHECK_EQ(d.get("video", "vsync"), "1");
    CHECK(!d.has("video", "nope"));

    // change one value: only that line differs, spacing + comment kept
    d.set("video", "vsync", "0");
    std::string s = d.serialize();
    CHECK(contains(s, "vsync = 0   ; keep\r\n"));
    CHECK(contains(s, "; 4:3 (original), 16:9 (stretched)\r\n"));
    CHECK(contains(s, "elf = C:\\Games\\SCES_500.06 ; my path\r\n"));
    CHECK_EQ(countOf(s, "\r\n"), countOf(kDrakanIni, "\r\n"));
    CHECK(!contains(s, "\r\r"));

    // new key in existing section: after the last key of that section, before the blank line
    d.set("video", "frame_limit", "60", "frame rate cap");
    s = d.serialize();
    const size_t pFilter = s.find("filter = game\r\n"), pFl = s.find("frame_limit = 60\r\n"),
                 pAudio = s.find("[audio]");
    CHECK(pFilter != std::string::npos && pFl != std::string::npos && pFilter < pFl && pFl < pAudio);
    CHECK(contains(s, "; frame rate cap\r\nframe_limit = 60\r\n\r\n[audio]"));

    // new section at the end
    d.set("settings_new", "x", "1");
    s = d.serialize();
    CHECK(contains(s, "mystery = 42  # keep me\r\n\r\n[settings_new]\r\nx = 1\r\n"));

    // last section without trailing newline
    IniDoc e = IniDoc::parse("[a]\nk = v", ";");
    e.set("a", "n", "2");
    CHECK_EQ(e.serialize(), "[a]\nk = v\nn = 2");
    e.set("b", "z", "3");
    CHECK_EQ(e.serialize(), "[a]\nk = v\nn = 2\n\n[b]\nz = 3\n");

    // remove
    IniDoc r = IniDoc::parse("[a]\nk = 1\nk = 2\nj = 3\n", ";");
    CHECK_EQ(r.get("a", "k"), "2"); // last wins
    r.remove("a", "k");
    CHECK_EQ(r.serialize(), "[a]\nj = 3\n");
    // empty value / key without spaces
    IniDoc q = IniDoc::parse("[a]\nk=v;c\nn=\n", ";");
    CHECK_EQ(q.get("a", "k"), "v;c"); // ';' needs leading whitespace
    CHECK_EQ(q.get("a", "n"), "");
    q.set("a", "k", "w");
    CHECK_EQ(q.serialize(), "[a]\nk=w\nn=\n");
}

static Settings loadAll(const char* d, const char* i) {
    SettingsStore st;
    st.loadFromText(d, i);
    return st.loaded();
}

static void testDefaults() {
    SettingsStore st;
    const Settings& d = st.defaults();
    CHECK(d.video.vsync && d.video.windowWidth == 1280 && d.video.windowHeight == 960 && d.video.scaleAuto);
    CHECK(d.video.aspect == Aspect::Ratio4x3 && d.video.filter == TexFilter::Game &&
          d.video.deinterlace == Deinterlace::Weave);
    CHECK(d.audio.enabled && d.audio.volume == 100 && d.audio.device == "default");
    CHECK(d.general.skipMemcardWarning);
    CHECK(!d.video.dlssNeural);
    CHECK(d.controls.lookMode == LookMode::Direct && d.controls.toggleKey == "F10" && !d.controls.invertY);
    CHECK(d.controls.game.lines.size() > 25 && d.controls.menu.lines.size() > 15);
    CHECK((d.controls.game.sourcesFor("TRIANGLE") == std::vector<std::string>{"SPACE"}));
    CHECK((d.controls.game.sourcesFor("CROSS") == std::vector<std::string>{"LCONTROL", "C", "ENTER", "NUMPADENTER"}));
    CHECK((d.controls.menu.sourcesFor("CIRCLE") == std::vector<std::string>{"MOUSE2", "BACKSPACE", "ESC"}));
    CHECK((d.controls.menu.sourcesFor("START") == std::vector<std::string>{"MOUSE2", "BACKSPACE", "ESC"}));
    // every catalogue action of the game layer has a default binding (except the unbound L3 / RSTICK_* and ACT:0x17,
    // the old default of I, which the default file now binds to VIEW_STRIP)
    for (const auto& a : gameActions()) {
        const std::string id = a.id;
        if (id == "L3" || id.rfind("RSTICK_", 0) == 0 || id == "ACT:0x17")
            continue;
        CHECK(!d.controls.game.sourcesFor(id).empty());
    }
    for (const auto& a : menuActions())
        CHECK(!d.controls.menu.sourcesFor(a.id).empty());
    // a campaign without spells: Circle is shown as Parry in the game layer only
    {
        const ActionDef* circle = nullptr;
        for (const auto& a : gameActions())
            if (std::string(a.id) == "CIRCLE")
                circle = &a;
        CHECK(circle && gameHasSpells() && std::string(actionLabel(*circle)) == "Use Magic / Parry");
        setGameHasSpells(false);
        CHECK(std::string(actionLabel(*circle)) == "Parry");
        for (const auto& a : menuActions())
            CHECK(std::string(actionLabel(a)) == a.label);
        setGameHasSpells(true);
        CHECK(std::string(actionLabel(*circle)) == "Use Magic / Parry");
        // The disc texts replaced without spells: every language, none speaks of spells or magic, no em-dash (0x97 in
        // Windows-1252), short enough for the game's 256-byte text buffers; other ids keep the disc's text.
        for (unsigned id : {10u, 150u})
            for (int lang = 0; lang < 5; ++lang) {
                const char* t = textWithoutSpells(id, lang);
                CHECK(t != nullptr);
                std::string low = t ? t : "";
                for (char& ch : low)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                for (const char* word : {"spell", "magic", "magie", "magia", "zauber", "sort", "hechizo", "incantesim"})
                    CHECK(low.find(word) == std::string::npos);
                CHECK(low.find('\x97') == std::string::npos && low.size() < 256 && !low.empty());
            }
        CHECK(textWithoutSpells(150, 5) == nullptr && textWithoutSpells(149, 0) == nullptr &&
              textWithoutSpells(156, 0) == nullptr && textWithoutSpells(10, -1) == nullptr);
    }
    // all default sources are known names
    for (const auto& l : d.controls.game.lines)
        CHECK(isKnownSource(l.source));
    for (const auto& l : d.controls.menu.lines)
        CHECK(isKnownSource(l.source));
    // loading nothing equals the defaults
    Settings z = loadAll("", "");
    CHECK(z.video == d.video && z.audio == d.audio && z.general == d.general);
    CHECK(z.controls.game.lines.size() == d.controls.game.lines.size());
}

static void testLoad() {
    Settings s = loadAll(kDrakanIni, kInputIni);
    CHECK(s.video.vsync && s.video.aspect == Aspect::Ratio4x3 && s.video.scaleAuto);
    CHECK(s.audio.device == "Speakers (Realtek #2)");
    CHECK(s.controls.captureMouse && s.controls.sensX == 0.0020f);
    CHECK_EQ(s.controls.game.lines.size(), 11u); // seven explicit bindings plus migrated F5/F8/F3/LALT
    CHECK((s.controls.game.sourcesFor("DIRECTIONAL_ATTACK") == std::vector<std::string>{"LALT"}));
    CHECK_EQ(s.controls.directionalAttack, std::string("modifier"));
    CHECK_EQ(s.controls.menu.lines.size(), 2u);
    CHECK((s.controls.menu.sourcesFor("CIRCLE") == std::vector<std::string>{"ESC"}));
    CHECK(s.controls.game.lines[1].docLine >= 0);
    // fullscreen=1 -> borderless; window_mode overrides
    Settings f = loadAll("[video]\nfullscreen = 1\n", "");
    CHECK(f.video.windowMode == WindowMode::Borderless);
    f = loadAll("[video]\nfullscreen = 1\nwindow_mode = exclusive\n", "");
    CHECK(f.video.windowMode == WindowMode::Exclusive);
    f = loadAll("[video]\nscale = 5\naspect = 16:9\nvsync = off\nfilter = BILINEAR\ndeinterlace = nonsense\n", "");
    CHECK(!f.video.scaleAuto && f.video.scale == 5 && f.video.aspect == Aspect::Ratio16x9 && !f.video.vsync &&
          f.video.filter == TexFilter::Bilinear);
    CHECK(f.video.deinterlace == Deinterlace::Weave); // unknown value -> default
    f = loadAll("[video]\ndlss_neural = on\ndlss = off\n", "");
    CHECK(f.video.dlssNeural && f.video.dlss == "off");
    CHECK(f.video.dlssNeuralResolution == "output"); // default
    // Frame generation: off by default, unknown words keep the default, "on" is the smallest amount.
    CHECK(f.video.frameGeneration == "off" && f.video.frameGenerator == "auto" && f.video.reflex == "off");
    f = loadAll("[video]\nframe_generation = 4X\nframe_generator = FSR\nreflex = Boost\n", "");
    CHECK(f.video.frameGeneration == "4x" && f.video.frameGenerator == "fsr" && f.video.reflex == "boost");
    f = loadAll("[video]\nframe_generation = on\nframe_generator = intel\nreflex = maybe\n", "");
    CHECK(f.video.frameGeneration == "2x" && f.video.frameGenerator == "auto" && f.video.reflex == "off");
    f = loadAll("[video]\nframe_generation = 8x\n", "");
    CHECK(f.video.frameGeneration == "off");
    f = loadAll("[video]\ndlss_neural_resolution = Render\n", "");
    CHECK(f.video.dlssNeuralResolution == "render");
    f = loadAll("[video]\ndlss_neural_resolution = quarter\n", "");
    CHECK(f.video.dlssNeuralResolution == "output"); // unknown value -> default
    CHECK(f.video.dlssNeuralStyle == "natural" && f.video.dlssNeuralStrength == 1.0f);
    f = loadAll("[video]\ndlss_neural_style = Cinematic\ndlss_neural_strength = 0.5\n", "");
    CHECK(f.video.dlssNeuralStyle == "cinematic" && f.video.dlssNeuralStrength == 0.5f);
    f = loadAll("[video]\ndlss_neural_resolution = Half\n", "");
    CHECK(f.video.dlssNeuralResolution == "half");
    CHECK(f.video.dlssNeuralKeepColors);
    f = loadAll("[video]\ndlss_neural_keep_colors = 0\n", "");
    CHECK(!f.video.dlssNeuralKeepColors);
    f = loadAll("[video]\ndlss_neural_style = 7\n", "");
    CHECK(f.video.dlssNeuralStyle == "natural");
}

static void testWorldRate() {
    SettingsStore st;
    CHECK_EQ(VideoSettings{}.worldRate, 0);
    CHECK_EQ(st.defaults().video.worldRate, 0);
    CHECK(HostCaps{}.restartKeys.count("video.world_rate") == 1);
    CHECK_EQ(settingLabel("video.world_rate"), "World frame rate");
    CHECK_EQ(settingLabel("video.frame_limit"), "Frame rate limit");
    auto rateText = [](int rate) { return rate == 0 ? std::string("uncapped") : std::to_string(rate); };
    for (int rate : {30, 60, 0}) {
        const std::string text =
            "[video]\nworld_rate = " + rateText(rate) + " ; keep\nframe_limit = 144\ncustom = untouched\n";
        st.loadFromText(text, kInputIni);
        CHECK_EQ(st.loaded().video.worldRate, rate);
        CHECK_EQ(st.loaded().video.frameLimit, 144); // Presentation caps above 60 remain valid.
        std::string a, b;
        st.render(st.loaded(), a, b);
        CHECK_EQ(a, text);
        CHECK_EQ(b, kInputIni);
        for (int nextRate : {30, 60, 0}) {
            if (nextRate == rate)
                continue;
            Settings next = st.loaded();
            next.video.worldRate = nextRate;
            CHECK(!(next.video == st.loaded().video));
            CHECK((changedKeys(st.loaded(), next) == std::vector<std::string>{"video.world_rate"}));
            st.render(next, a, b);
            CHECK_EQ(a, "[video]\nworld_rate = " + rateText(nextRate) +
                            " ; keep\nframe_limit = 144\ncustom = untouched\n");
            CHECK_EQ(b, kInputIni);
            SettingsStore roundtrip;
            roundtrip.loadFromText(a, b);
            CHECK_EQ(roundtrip.loaded().video.worldRate, nextRate);
        }
    }
    for (const char* token : {"UNCAPPED", "UnCaPpEd", "  uncapped  "}) {
        const std::string text = std::string("[video]\nworld_rate = ") + token + " ; keep\n";
        st.loadFromText(text, kInputIni);
        CHECK_EQ(st.loaded().video.worldRate, 0);
        std::string a, b;
        st.render(st.loaded(), a, b);
        CHECK_EQ(a, text);
        CHECK_EQ(b, kInputIni);
    }
    for (const char* invalid : {"", "0", "-30", "29", "31", "59", "61", "120", "144", "auto", "60.0", "60fps",
                                "uncappedfps", "unlimited", "0x3c", "4294967356", "99999999999999999999"}) {
        const std::string text = std::string("[video]\nworld_rate = ") + invalid + "\n";
        st.loadFromText(text, kInputIni);
        CHECK_EQ(st.loaded().video.worldRate, 30);
        std::string a, b;
        st.render(st.loaded(), a, b);
        CHECK_EQ(a, text); // Preserve hand-edited invalid text on an unchanged save.
    }
    st.loadFromText(kDrakanIni, kInputIni); // Missing keys use uncapped without rewriting the file.
    CHECK_EQ(st.loaded().video.worldRate, 0);
    Settings next = st.loaded();
    std::string a, b;
    st.render(next, a, b);
    CHECK_EQ(a, kDrakanIni);
    next.video.worldRate = 30;
    st.render(next, a, b);
    CHECK(contains(a, "world_rate = 30\r\n"));
    SettingsStore originalRoundtrip;
    originalRoundtrip.loadFromText(a, b);
    CHECK_EQ(originalRoundtrip.loaded().video.worldRate, 30);
    st.loadFromText(a, b);
    next = st.loaded();
    next.video.worldRate = 0;
    st.render(next, a, b);
    CHECK(contains(a, "world_rate = uncapped\r\n"));
    CHECK(contains(a, "default, no fixed upper limit"));
    CHECK(contains(a, "restart required\r\n"));
    CHECK(!contains(a, "frame_limit"));
    CHECK_EQ(b, kInputIni);
    SettingsStore uncappedRoundtrip;
    uncappedRoundtrip.loadFromText(a, b);
    CHECK_EQ(uncappedRoundtrip.loaded().video.worldRate, 0);
    next.video.worldRate = 60;
    st.render(next, a, b);
    CHECK(contains(a, "world_rate = 60\r\n"));
    CHECK(contains(a, "restart required\r\n"));
    CHECK(contains(a, "frame_limit") == false);
    CHECK_EQ(b, kInputIni);
    SettingsStore roundtrip;
    roundtrip.loadFromText(a, b);
    CHECK_EQ(roundtrip.loaded().video.worldRate, 60);
    for (int invalid : {-1, 120, 144}) {
        next = uncappedRoundtrip.loaded();
        next.video.worldRate = invalid; // Programmatic invalid values still serialize as 30.
        uncappedRoundtrip.render(next, a, b);
        CHECK(contains(a, "world_rate = 30\r\n"));
        CHECK(!contains(a, "world_rate = " + std::to_string(invalid)));
    }
}

static void testSaveMinimalDiff() {
    SettingsStore st;
    st.loadFromText(kDrakanIni, kInputIni);
    Settings s = st.loaded();
    std::string a, b;
    st.render(s, a, b);
    CHECK_EQ(a, kDrakanIni); // no change -> byte identical
    CHECK_EQ(b, kInputIni);

    // video: vsync off, aspect 16:9, window mode borderless, new keys
    s.video.vsync = false;
    s.video.aspect = Aspect::Ratio16x9;
    s.video.windowMode = WindowMode::Borderless;
    s.video.frameLimit = 120;
    s.video.anisotropic = 8;
    s.video.dlssNeural = true;
    s.video.dlssNeuralResolution = "render";
    s.video.dlssNeuralStyle = "standard";
    s.video.dlssNeuralStrength = 0.6f;
    s.video.dlssNeuralKeepColors = false;
    s.audio.volume = 80;
    st.render(s, a, b);
    CHECK(contains(a, "vsync = 0   ; keep\r\n"));
    CHECK(contains(a, "aspect = 16:9\r\n"));
    CHECK(contains(a, "fullscreen = 1\r\n"));
    CHECK(contains(a, "window_mode = borderless\r\n"));
    CHECK(contains(a, "frame_limit = 120\r\n"));
    CHECK(contains(a, "anisotropic = 8\r\n"));
    CHECK(contains(a, "dlss_neural = 1\r\n"));
    CHECK(contains(a, "dlss_neural_resolution = render\r\n"));
    CHECK(contains(a, "dlss_neural_style = standard\r\n"));
    CHECK(contains(a, "dlss_neural_strength = 0.60\r\n"));
    CHECK(contains(a, "dlss_neural_keep_colors = 0\r\n"));
    CHECK(contains(a, "volume = 80\r\n"));
    CHECK(contains(a, "device = Speakers (Realtek #2)\r\n"));
    CHECK(contains(a, "mystery = 42  # keep me\r\n"));
    CHECK(contains(a, "elf = C:\\Games\\SCES_500.06 ; my path\r\n"));
    CHECK_EQ(b, kInputIni); // input file untouched
    // reload what we wrote and compare
    SettingsStore st2;
    st2.loadFromText(a, b);
    CHECK(st2.loaded().video == s.video);
    CHECK(st2.loaded().audio == s.audio);
    // changedKeys
    auto ch = changedKeys(st.loaded(), s);
    CHECK(std::find(ch.begin(), ch.end(), "video.vsync") != ch.end());
    CHECK(std::find(ch.begin(), ch.end(), "video.dlss_neural") != ch.end());
    CHECK(std::find(ch.begin(), ch.end(), "video.dlss_neural_resolution") != ch.end());
    CHECK(std::find(ch.begin(), ch.end(), "video.frame_limit") != ch.end());
    CHECK(std::find(ch.begin(), ch.end(), "audio.volume") != ch.end());
    CHECK(std::find(ch.begin(), ch.end(), "audio.device") == ch.end());
    CHECK(changedKeys(st.loaded(), st.loaded()).empty());

    // input: sensitivity / invert, unknown key kept, comments kept
    Settings t = st.loaded();
    t.controls.sensX = 0.0035f;
    t.controls.invertY = true;
    t.controls.invertX = true;
    t.controls.lookMode = LookMode::Stick;
    t.controls.toggleRun = true;
    t.controls.directionalAttack = "tap";
    st.render(t, a, b);
    CHECK_EQ(a, kDrakanIni);
    CHECK(contains(b, "sensitivity_x = 0.0035     ; radians per count\n"));
    CHECK(contains(b, "invert_y = 1\n"));
    CHECK(contains(b, "invert_x = 1"));
    SettingsStore roundtrip;
    roundtrip.loadFromText(a, b);
    CHECK(roundtrip.loaded().controls.invertX && roundtrip.loaded().controls.invertY);
    CHECK(roundtrip.loaded().controls.toggleRun);
    CHECK_EQ(roundtrip.loaded().controls.directionalAttack, std::string("tap"));
    CHECK(contains(b, "directional_attack = tap"));
    CHECK(contains(b, "look_mode = stick\n"));
    CHECK(contains(b, "custom_key = hello         # unknown keys survive\n"));
    CHECK(contains(b, "[unknown_section]\nkeep = me\n"));
    CHECK(!contains(b, "\r")); // LF file stays LF
}

static void testTextSizes() {
    SettingsStore store;
    store.loadFromText("[general]\nmodern_text_scale = 1.25\n[subtitles]\nsize = 2\ndialogue_scale = 1.15\n", "");
    Settings edited = store.loaded();
    CHECK_EQ(edited.general.modernTextScale, 1.25f);
    CHECK_EQ(edited.subtitles.dialogueScale, 1.15f);
    CHECK_EQ(edited.subtitles.size, 2.0f);
    edited.subtitles.dialogueScale = 1.4f;
    std::string game, input;
    store.render(edited, game, input);
    store.loadFromText(game, input);
    CHECK_EQ(store.loaded().subtitles.dialogueScale, 1.4f);
    CHECK_EQ(store.loaded().general.modernTextScale, 1.25f);
    CHECK(resetPageDefaults(edited, store.defaults(), "gameplay"));
    CHECK_EQ(edited.subtitles.dialogueScale, 1.0f);
    CHECK_EQ(edited.general.modernTextScale, 1.0f);
}

static void testAmbientOcclusion() {
    SettingsStore store;
    store.loadFromText("[video]\nambient_occlusion = SSAO\n", "");
    CHECK_EQ(store.loaded().video.ambientOcclusion, "ssao");
    Settings edited = store.loaded();
    edited.video.ambientOcclusion = "hbao";
    std::string game, input;
    store.render(edited, game, input);
    store.loadFromText(game, input);
    CHECK_EQ(store.loaded().video.ambientOcclusion, "hbao");
}

static void testUiFont() {
    SettingsStore store;
    store.loadFromText("[general]\nui_font = GAME\nui_font_path = fonts/My Font.ttf\n", "");
    CHECK_EQ(store.loaded().general.uiFont, "game");
    Settings edited = store.loaded();
    edited.general.uiFont = "custom";
    std::string game, input;
    store.render(edited, game, input);
    store.loadFromText(game, input);
    CHECK(uiFontFromName(store.loaded().general.uiFont) == UiFont::Custom);
    CHECK_EQ(store.loaded().general.uiFontPath, "fonts/My Font.ttf");
    CHECK(resetPageDefaults(edited, store.defaults(), "gameplay"));
    CHECK_EQ(edited.general.uiFont, "builtin");
    CHECK_EQ(edited.general.uiFontPath, "fonts/My Font.ttf");
}

static void testBindings() {
    {
        SettingsStore debug;
        debug.loadFromText("", "[bindings]\nW = LSTICK_UP\n");
        Settings s = debug.loaded();
        CHECK((s.controls.game.sourcesFor("DEBUG_MENU") == std::vector<std::string>{"F3"}));
        s.controls.game.clearAction("DEBUG_MENU");
        s.controls.game.bind("DEBUG_MENU", "F12");
        std::string a, b;
        debug.render(s, a, b);
        CHECK(contains(b, "F12 = DEBUG_MENU"));
        CHECK(contains(b, "F3 = NONE"));
        SettingsStore reload;
        reload.loadFromText(a, b);
        CHECK((reload.loaded().controls.game.sourcesFor("DEBUG_MENU") == std::vector<std::string>{"F12"}));
        CHECK_EQ(debug.defaults().controls.debugMenuCombo, "L3+R3");
        debug.loadFromText("", "[gamepad]\ndebug_menu_combo = SELECT+R3\n");
        CHECK_EQ(debug.loaded().controls.debugMenuCombo, "SELECT+R3");
        CHECK_EQ(settingLabel("input.gamepad.debug_menu_combo"), "Debug menu shortcut");
    }
    {
        SettingsStore store;
        store.loadFromText("", "[gamepad]\nenabled = 1\n");
        Settings s = store.loaded();
        CHECK_EQ(s.controls.gamepadLayout, "auto");
        s.controls.gamepadLayout = "native";
        std::string game, input;
        store.render(s, game, input);
        SettingsStore reload;
        reload.loadFromText(game, input);
        CHECK_EQ(reload.loaded().controls.gamepadLayout, "native");
    }
    {
        SettingsStore quick;
        quick.loadFromText("", "[bindings]\nW = LSTICK_UP\n");
        Settings s = quick.loaded();
        CHECK((s.controls.game.sourcesFor("QUICKSAVE") == std::vector<std::string>{"F5"}));
        CHECK((s.controls.game.sourcesFor("QUICKLOAD") == std::vector<std::string>{"F8"}));
        s.controls.game.clearAction("QUICKSAVE");
        std::string a, b;
        quick.render(s, a, b);
        CHECK(contains(b, "F5 = NONE"));
        SettingsStore reload;
        reload.loadFromText(a, b);
        CHECK(reload.loaded().controls.game.sourcesFor("QUICKSAVE").empty());
        quick.loadFromText("", "[bindings]\nL = QUICKLOAD\n");
        s = quick.loaded();
        s.controls.game.clearAction("QUICKLOAD");
        quick.render(s, a, b);
        CHECK(contains(b, "F8 = NONE"));
        CHECK(contains(b, "L = NONE"));
    }
    SettingsStore st;
    st.loadFromText(kDrakanIni, kInputIni);
    Settings s = st.loaded();
    std::string a, b;
    // the old slot action is shown as quick slot 1 (input Config::migrate does the same); the file line is kept
    CHECK((s.controls.game.actionsFor("1") == std::vector<std::string>{"QUICK1"}));

    // rebind Jump from SPACE to X
    s.controls.game.unbind("TRIANGLE", "SPACE");
    s.controls.game.bind("TRIANGLE", "X");
    st.render(s, a, b);
    CHECK(!contains(b, "SPACE = TRIANGLE"));
    CHECK(contains(b, "ESC = START\n; weapon slots\n1 = ACT:0x02\n"));
    CHECK(contains(b, "X = TRIANGLE\n\n[menu_bindings]")); // new line after the last binding
    CHECK(contains(b, "; movement\nW = LSTICK_UP\nLCONTROL = CROSS\n"));
    CHECK(contains(b, "ESC = START | CIRCLE       ; back and resume\n"));
    SettingsStore st2;
    st2.loadFromText(a, b);
    CHECK((st2.loaded().controls.game.sourcesFor("TRIANGLE") == std::vector<std::string>{"X"}));
    CHECK(st2.loaded().controls.game == s.controls.game);

    // second source on an existing line: append the action to it ("C = CROSS" gets "| TRIANGLE")
    Settings t = st.loaded();
    t.controls.game.bind("TRIANGLE", "C");
    st.render(t, a, b);
    CHECK(contains(b, "C = CROSS | TRIANGLE\n"));

    // remove an action from a multi-action line, inline comment survives
    Settings u = st.loaded();
    u.controls.menu.unbind("CIRCLE", "ESC");
    st.render(u, a, b);
    CHECK(contains(b, "ESC = START       ; back and resume\n") || contains(b, "ESC = START ; back and resume\n"));
    // clear an action entirely (both lines of CROSS) -> lines deleted
    Settings w = st.loaded();
    w.controls.game.clearAction("CROSS");
    st.render(w, a, b);
    CHECK(!contains(b, "LCONTROL = CROSS") && !contains(b, "C = CROSS"));
    CHECK(contains(b, "; movement\nW = LSTICK_UP\nSPACE = TRIANGLE           ; Jump\nMOUSE1 = SQUARE\n"));

    // steal a key: clearSource removes it from the other action
    Settings x = st.loaded();
    x.controls.game.clearSource("MOUSE1");
    x.controls.game.bind("CIRCLE", "MOUSE1");
    CHECK((x.controls.game.sourcesFor("SQUARE").empty()));
    CHECK((x.controls.game.sourcesFor("CIRCLE") == std::vector<std::string>{"MOUSE1"}));

    // file without bindings section: defaults are used; unchanged -> nothing written; changed -> section created
    SettingsStore nb;
    nb.loadFromText("", "[general]\ncapture_mouse = 1\n");
    CHECK(nb.loaded().controls.game.lines.size() > 25);
    nb.render(nb.loaded(), a, b);
    CHECK_EQ(b, "[general]\ncapture_mouse = 1\n");
    Settings y = nb.loaded();
    y.controls.game.unbind("TRIANGLE", "SPACE");
    y.controls.game.bind("TRIANGLE", "F");
    nb.render(y, a, b);
    CHECK(contains(b, "[bindings]\nW = LSTICK_UP\n"));
    CHECK(contains(b, "F = TRIANGLE") || contains(b, "F = R2 | TRIANGLE"));
    CHECK(!contains(b, "[menu_bindings]")); // untouched layer is not written
    SettingsStore nb2;
    nb2.loadFromText(a, b);
    CHECK(nb2.loaded().controls.game == y.controls.game ||
          nb2.loaded().controls.game.lines.size() == y.controls.game.lines.size());

    // display names
    CHECK_EQ(sourceDisplayName("LCONTROL"), "Left Ctrl");
    CHECK_EQ(sourceDisplayName("MOUSE2"), "Right Mouse");
    CHECK_EQ(sourceDisplayName("NUMPAD7"), "Num 7");
    CHECK_EQ(sourceDisplayName("W"), "W");
    CHECK(!reservedReason("F1", "F10").empty() && !reservedReason("F10", "F10").empty() &&
          reservedReason("W", "F10").empty());
}

static void testFileIo() {
    // in-memory FileIO + write-failure handling
    std::string store[2];
    FileIO io;
    io.read = [&](const std::string& p, std::string& out) {
        if (p == "a.ini") {
            if (store[0].empty())
                return false;
            out = store[0];
            return true;
        }
        if (store[1].empty())
            return false;
        out = store[1];
        return true;
    };
    io.write = [&](const std::string& p, const std::string& d) {
        if (p == "a.ini")
            store[0] = d;
        else
            store[1] = d;
        return true;
    };
    Paths p;
    p.drakanIni = "a.ini";
    p.inputIni = "b.ini";
    SettingsStore st(p, io);
    std::string w;
    st.load(&w);
    CHECK(contains(w, "a.ini") && contains(w, "b.ini")); // missing files reported
    Settings s = st.loaded();
    s.video.vsync = false;
    s.controls.invertY = true;
    std::string err;
    CHECK(st.save(s, &err));
    CHECK(contains(store[0], "[video]") && contains(store[0], "vsync = 0"));
    CHECK(contains(store[1], "[bindings]") &&
          contains(store[1], "invert_y = 1")); // input file seeded from the defaults, complete
    CHECK(contains(store[1], "toggle_key = F10"));
    SettingsStore st3(p, io);
    st3.load();
    CHECK(st3.loaded().video.vsync == false && st3.loaded().controls.invertY);
    // saving again without changes does not rewrite
    int writes = 0;
    io.write = [&](const std::string&, const std::string&) {
        ++writes;
        return true;
    };
    SettingsStore st4(p, io);
    st4.load();
    CHECK(st4.save(st4.loaded()));
    CHECK_EQ(writes, 0);
    io.write = [&](const std::string&, const std::string&) { return false; };
    SettingsStore st5(p, io);
    st5.load();
    Settings z = st5.loaded();
    z.audio.volume = 5;
    CHECK(!st5.save(z, &err));
}

static std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void testRealFiles(int argc, char** argv) {
    if (argc > 1) {
        const std::string t = slurp(argv[1]);
        if (!t.empty()) {
            SettingsStore st;
            st.loadFromText("", t);
            const Settings& s = st.loaded();
            std::printf("real input ini %s: %zu game bindings, %zu menu bindings\n", argv[1],
                        s.controls.game.lines.size(), s.controls.menu.lines.size());
            CHECK(s.controls.game.lines.size() > 10);
            std::string a, b;
            st.render(s, a, b);
            CHECK(b == t); // identity on a real file
            // change + reload keeps everything else
            Settings c = s;
            c.controls.game.unbind("TRIANGLE", "SPACE");
            c.controls.game.bind("TRIANGLE", "G");
            st.render(c, a, b);
            SettingsStore st2;
            st2.loadFromText("", b);
            CHECK(st2.loaded().controls.game == c.controls.game);
            CHECK(countOf(b, "\n") + 0 >= countOf(t, "\n") - 1);
        }
    }
    if (argc > 2) {
        const std::string t = slurp(argv[2]);
        if (!t.empty()) {
            SettingsStore st;
            st.loadFromText(t, "");
            std::string a, b;
            st.render(st.loaded(), a, b);
            CHECK(a == t);
            std::printf("real drakan.ini %s: round trip identical\n", argv[2]);
        }
    }
}

static void testInventoryScreen() {
    SettingsStore st;
    CHECK(st.defaults().general.inventoryScreen == InventoryScreen::Native);
    st.loadFromText("[general]\ninventory_screen = Modern\n", "");
    CHECK(st.loaded().general.inventoryScreen == InventoryScreen::Modern);
    st.loadFromText("[general]\ninventory_screen = sidebar\n", ""); // unknown value -> default
    CHECK(st.loaded().general.inventoryScreen == InventoryScreen::Native);
    auto edited = st.loaded();
    edited.general.inventoryScreen = InventoryScreen::Modern;
    const auto keys = changedKeys(st.loaded(), edited);
    CHECK((keys == std::vector<std::string>{"general.inventory_screen"}));
    CHECK_EQ(settingLabel("general.inventory_screen"), "Inventory screen");
    std::string a, b;
    st.render(edited, a, b);
    CHECK(contains(a, "inventory_screen = modern"));
    SettingsStore reread;
    reread.loadFromText(a, b);
    CHECK(reread.loaded().general.inventoryScreen == InventoryScreen::Modern);
}

static void testPauseMenu() {
    SettingsStore st;
    CHECK(st.defaults().general.pauseMenu == PauseMenu::Native);
    st.loadFromText("[general]\npause_menu = modern\n", "");
    CHECK(st.loaded().general.pauseMenu == PauseMenu::Modern);
    st.loadFromText("[general]\npause_menu = overlay\n", ""); // unknown value -> default
    CHECK(st.loaded().general.pauseMenu == PauseMenu::Native);
    auto edited = st.loaded();
    edited.general.pauseMenu = PauseMenu::Modern;
    CHECK((changedKeys(st.loaded(), edited) == std::vector<std::string>{"general.pause_menu"}));
    CHECK_EQ(settingLabel("general.pause_menu"), "Pause menu");
    std::string a, b;
    st.render(edited, a, b);
    CHECK(contains(a, "pause_menu = modern"));
    SettingsStore reread;
    reread.loadFromText(a, b);
    CHECK(reread.loaded().general.pauseMenu == PauseMenu::Modern);
}

static void testDualWield() {
    SettingsStore st;
    CHECK(!st.defaults().general.dualWield);
    st.loadFromText("[general]\ndual_wield = 1\n", "");
    CHECK(st.loaded().general.dualWield);
    st.loadFromText("[general]\ndual_wield = 0\n", "");
    CHECK(!st.loaded().general.dualWield);
    auto edited = st.loaded();
    edited.general.dualWield = true;
    CHECK((changedKeys(st.loaded(), edited) == std::vector<std::string>{"general.dual_wield"}));
    CHECK_EQ(settingLabel("general.dual_wield"), "Dual wielding");
    std::string a, b;
    st.render(edited, a, b);
    CHECK(contains(a, "dual_wield = 1"));
    SettingsStore reread;
    reread.loadFromText(a, b);
    CHECK(reread.loaded().general.dualWield);
}

static void testIssueReporting() {
    SettingsStore store;
    CHECK(store.loaded().general.showIssueReporting);
    auto edited = store.loaded();
    edited.general.showIssueReporting = false;
    CHECK((changedKeys(store.loaded(), edited) == std::vector<std::string>{"general.show_issue_reporting"}));
    std::string game, input;
    store.render(edited, game, input);
    CHECK(contains(game, "show_issue_reporting = 0"));
    store.loadFromText(game, input);
    CHECK(!store.loaded().general.showIssueReporting);
}

static void testDebugMenu() {
    SettingsStore st;
    CHECK(!st.defaults().general.debugMenu);
    CHECK(!st.defaults().general.ootfDebugGold);
    st.loadFromText("[general]\ndebug_menu = 1\nootf_debug_gold = 1\n", "");
    CHECK(st.loaded().general.debugMenu);
    CHECK(st.loaded().general.ootfDebugGold);
    auto edited = st.loaded();
    edited.general.debugMenu = false;
    edited.general.ootfDebugGold = false;
    CHECK((changedKeys(st.loaded(), edited) ==
           std::vector<std::string>{"general.debug_menu", "general.ootf_debug_gold"}));
    CHECK_EQ(settingLabel("general.debug_menu"), "Developer debug menu");
    std::string a, b;
    st.render(edited, a, b);
    CHECK(contains(a, "debug_menu = 0"));
    CHECK(contains(a, "ootf_debug_gold = 0"));
}

static void testSaveAndTitleMenus() {
    SettingsStore st;
    CHECK(st.defaults().general.saveMenu == SaveMenu::Native);
    CHECK(st.defaults().general.titleMenu == TitleMenu::Native);
    st.loadFromText("[general]\nsave_menu = Modern\ntitle_menu = modern\n", "");
    CHECK(st.loaded().general.saveMenu == SaveMenu::Modern);
    CHECK(st.loaded().general.titleMenu == TitleMenu::Modern);
    st.loadFromText("[general]\nsave_menu = grid\ntitle_menu = 1\n", ""); // unknown values -> defaults
    CHECK(st.loaded().general.saveMenu == SaveMenu::Native);
    CHECK(st.loaded().general.titleMenu == TitleMenu::Native);
    auto edited = st.loaded();
    edited.general.saveMenu = SaveMenu::Modern;
    CHECK((changedKeys(st.loaded(), edited) == std::vector<std::string>{"general.save_menu"}));
    edited.general.titleMenu = TitleMenu::Modern;
    CHECK((changedKeys(st.loaded(), edited) == std::vector<std::string>{"general.save_menu", "general.title_menu"}));
    CHECK_EQ(settingLabel("general.save_menu"), "Save / load screens");
    CHECK_EQ(settingLabel("general.title_menu"), "Title menu");
    std::string a, b;
    st.render(edited, a, b);
    CHECK(contains(a, "save_menu = modern"));
    CHECK(contains(a, "title_menu = modern"));
    SettingsStore reread;
    reread.loadFromText(a, b);
    CHECK(reread.loaded().general.saveMenu == SaveMenu::Modern);
    CHECK(reread.loaded().general.titleMenu == TitleMenu::Modern);
    // Defaults are written as native.
    std::string d1, d2;
    st.render(st.defaults(), d1, d2);
    SettingsStore back;
    back.loadFromText(d1, d2);
    CHECK(back.loaded().general.saveMenu == SaveMenu::Native && back.loaded().general.titleMenu == TitleMenu::Native);
}

static void testCombatAndFovSettings() {
    SettingsStore st;
    st.loadFromText("[video]\nfov=100\n", "[mouse]\nfree_combat=0\n");
    CHECK(st.loaded().video.fieldOfView == 100);
    CHECK(!st.loaded().controls.freeCombat);
    auto edited = st.loaded();
    edited.video.fieldOfView = 110;
    edited.controls.freeCombat = true;
    std::string a, b;
    st.render(edited, a, b);
    SettingsStore reread;
    reread.loadFromText(a, b);
    CHECK(reread.loaded().video.fieldOfView == 110 && reread.loaded().controls.freeCombat);
    const auto changes = changedKeys(st.loaded(), edited);
    CHECK(std::find(changes.begin(), changes.end(), "video.fov") != changes.end());
    CHECK(std::find(changes.begin(), changes.end(), "input.mouse.free_combat") != changes.end());
    for (auto value : {"nan", "inf", "-inf", "junk"}) {
        st.loadFromText(std::string("[video]\nfov=") + value, "");
        CHECK(st.loaded().video.fieldOfView == 80);
    }
    st.loadFromText("[video]\nfov=999", "");
    CHECK(st.loaded().video.fieldOfView == 120);
    st.loadFromText("[video]\nfov=-999", "");
    CHECK(st.loaded().video.fieldOfView == 60);

    // Bow combat: ootf (default) | native (the original PS2 bow) | modern; classic and ps2 are accepted aliases.
    st.loadFromText("", "");
    CHECK(!st.loaded().controls.bowAimModern && !st.loaded().controls.bowAimNative);
    CHECK(settingValue(st.loaded(), "input.mouse.bow_aim") == "ootf");
    st.loadFromText("", "[mouse]\nbow_aim = ps2\n");
    CHECK(st.loaded().controls.bowAimNative && !st.loaded().controls.bowAimModern);
    CHECK(settingValue(st.loaded(), "input.mouse.bow_aim") == "native");
    auto bow = st.loaded();
    CHECK(setSettingValue(bow, "input.mouse.bow_aim", "modern"));
    CHECK(bow.controls.bowAimModern && !bow.controls.bowAimNative);
    CHECK(setSettingValue(bow, "input.mouse.bow_aim", "native"));
    std::string bowA, bowB;
    st.loadFromText("", "");
    st.render(bow, bowA, bowB);
    CHECK(bowB.find("bow_aim = native") != std::string::npos);
    SettingsStore bowBack;
    bowBack.loadFromText(bowA, bowB);
    CHECK(bowBack.loaded().controls.bowAimNative);
}

static void testMipBiasMode() {
    SettingsStore st;
    st.loadFromText("[video]\nmip_bias=auto\n", "");
    CHECK(st.loaded().video.mipBiasAuto);
    auto edited = st.loaded();
    CHECK(setSettingValue(edited, "video.mip_bias", "0"));
    CHECK(!edited.video.mipBiasAuto && edited.video.mipBias == 0);
    CHECK(changedKeys(st.loaded(), edited) == std::vector<std::string>{"video.mip_bias"});
    std::string a, b;
    st.render(edited, a, b);
    SettingsStore manual;
    manual.loadFromText(a, b);
    CHECK(!manual.loaded().video.mipBiasAuto && manual.loaded().video.mipBias == 0);
    edited = manual.loaded();
    CHECK(setSettingValue(edited, "video.mip_bias", "auto"));
    CHECK(edited.video.mipBiasAuto);
    manual.render(edited, a, b);
    SettingsStore automatic;
    automatic.loadFromText(a, b);
    CHECK(automatic.loaded().video.mipBiasAuto && settingValue(automatic.loaded(), "video.mip_bias") == "auto");
    edited = automatic.loaded();
    CHECK(setSettingValue(edited, "video.mip_bias", "-0.37"));
    CHECK(!edited.video.mipBiasAuto && edited.video.mipBias == -0.37f);
    for (const char* value : {"nan", "inf", "junk"}) {
        auto invalid = edited;
        CHECK(setSettingValue(invalid, "video.mip_bias", value));
        CHECK(invalid.video.mipBias == edited.video.mipBias && !invalid.video.mipBiasAuto);
    }
}

// Issue #7: rebinding onto a used key. The menus ask Replace / Use for both / Cancel; these are the two commits.
static void testRebindConflicts() {
    Settings d = loadAll("", "");
    BindingLayer g = d.controls.game;
    CHECK(g.actionsFor("LEFT") == std::vector<std::string>{"DPAD_LEFT"});
    // Replace: the wheel's previous command moves onto Left, the special move loses the key (no double command).
    BindingLayer r = g;
    bindSlot(r, "ACT:0x114", 1, "LEFT", true);
    CHECK(r.actionsFor("LEFT") == std::vector<std::string>{"ACT:0x114"});
    CHECK(r.sourcesFor("DPAD_LEFT").empty());
    CHECK(r.sourcesFor("ACT:0x114") == (std::vector<std::string>{"WHEELUP", "LEFT"}));
    // Use for both: the key sends both actions, the explicit choice of the conflict prompt.
    BindingLayer b = g;
    bindSlot(b, "ACT:0x114", 1, "LEFT", false);
    CHECK(b.actionsFor("LEFT") == (std::vector<std::string>{"DPAD_LEFT", "ACT:0x114"}));
    // Rebinding a slot replaces this action's old key in that slot, it does not add a third one.
    BindingLayer s = g;
    bindSlot(s, "ACT:0x114", 0, "PGUP", true);
    CHECK(s.sourcesFor("ACT:0x114") == std::vector<std::string>{"PGUP"} && s.actionsFor("WHEELUP").empty());
}

// Issue #7: the labels follow the game's controller scheme (A / B / C) and its separate Arokh table.
static void testControllerSchemes() {
    auto def = [](const char* id) -> const ActionDef& {
        for (const auto& a : gameActions())
            if (std::string(a.id) == id)
                return a;
        static const ActionDef none{"", "", "", ""};
        return none;
    };
    auto label = [&](const char* id) { return std::string(actionLabel(def(id))); };
    auto air = [&](const char* id) {
        const char* l = actionLabelOnArokh(def(id));
        return std::string(l ? l : "");
    };
    CHECK(controllerScheme() == 0);
    // The game's tables (analysis/input/tables.txt 0x511ed8 / 0x511ee8), one button each.
    CHECK(padCommand("L1", 0, PadMode::OnFoot) == 0x4009 && padCommand("L1", 0, PadMode::OnArokh) == 0x4034);
    CHECK(padCommand("R1", 0, PadMode::OnFoot) == 0x403a && padCommand("R1", 0, PadMode::OnArokh) == 0x4006);
    CHECK(padCommand("SQUARE", 1, PadMode::OnFoot) == 0x403a && padCommand("SQUARE", 1, PadMode::OnArokh) == 0x4034);
    CHECK(padCommand("R1", 2, PadMode::OnFoot) == 0x4006 && padCommand("R2", 2, PadMode::OnFoot) == 0x4007);
    CHECK(padCommand("R3", 1, PadMode::OnArokh) == 0x400a && padCommand("DPAD_UP", 0, PadMode::OnFoot) == 0);
    CHECK(padCommand("L1", 7, PadMode::OnFoot) == 0x4009); // out of range = A
    CHECK(actionHint(def("L1")).find("tap to use or hold to call Arokh") != std::string::npos);
    // Scheme A on foot keeps the old labels; on Arokh L1 / R1 change, Triangle / Cross climb / dive.
    CHECK(label("TRIANGLE") == "Jump" && label("CROSS") == "Crouch" && label("SQUARE") == "Attack" &&
          label("CIRCLE") == "Use Magic / Parry" && label("L1") == "Call Arokh / Use" &&
          label("R1") == "Quick Inventory" && label("R2") == "Toggle Targeting" &&
          label("L2") == "Next Target / Strafe");
    CHECK(air("L1") == "Previous breath / item" && air("R1") == "Attack" && air("TRIANGLE") == "Climb" &&
          air("CROSS") == "Dive" && air("SQUARE").empty() && air("CIRCLE").empty());
    CHECK(actionHint(def("R1")).find("scheme A") != std::string::npos &&
          actionHint(def("R1")).find("On Arokh: Attack") != std::string::npos);
    // R3 is the camera view toggle (0x400a) in every scheme; the wheel is context-dependent.
    CHECK(label("R3") == "Camera view toggle" && air("R3").empty());
    CHECK(label("ACT:0x114").find("context-dependent") != std::string::npos &&
          label("ACT:0x115").find("context-dependent") != std::string::npos);
    // Scheme C (JoyConfig_Scheme "2", the card of the report): E (L1) jumps, Q (R1) attacks, left mouse (Square) opens
    // the Quick Inventory, right mouse (Circle) is Next Target, and Magic / Parry moved to R2.
    setControllerScheme(2);
    CHECK(controllerScheme() == 2 && controllerSchemeLetter(controllerScheme()) == 'C');
    CHECK(actionHint(def("TRIANGLE")).find("tap to use or hold to call Arokh") != std::string::npos);
    CHECK(actionHint(def("L1")).find("hold to call") == std::string::npos);
    CHECK(label("L1") == "Jump" && label("L2") == "Crouch" && label("R1") == "Attack" &&
          label("SQUARE") == "Quick Inventory" && label("CIRCLE") == "Next Target / Strafe" &&
          label("R2") == "Use Magic / Parry" && label("TRIANGLE") == "Call Arokh / Use" &&
          label("CROSS") == "Toggle Targeting");
    CHECK(air("SQUARE") == "Previous breath / item" && air("L1") == "Climb" && air("R1").empty());
    setGameHasSpells(false); // the spell-free wording follows command 0x4007, wherever the scheme puts it
    CHECK(label("R2") == "Parry" && label("CIRCLE") == "Next Target / Strafe");
    setGameHasSpells(true);
    setControllerScheme(1);
    CHECK(label("CROSS") == "Attack" && label("SQUARE") == "Quick Inventory" && label("R1") == "Toggle Targeting" &&
          label("R2") == "Next Target / Strafe" && air("SQUARE") == "Previous breath / item");
    CHECK(actionHint(def("CROSS")).find("scheme B") != std::string::npos);
    // The menu layer reuses the button ids with its own labels: never scheme dependent.
    for (const auto& a : menuActions())
        CHECK(std::string(actionLabel(a)) == a.label && actionLabelOnArokh(a) == nullptr);
    setControllerScheme(-3);
    CHECK(controllerScheme() == 0);
    setControllerScheme(0);
}

// drakan_input.ini values follow the schema the game's own reader uses (input/IniSchema.h): what the game rejects the
// settings menus reject too (the setting keeps its value), and accepted values are kept in their written spelling.
static void testInputSchema() {
    for (const std::string& key : settingKeys()) {
        if (key.rfind("input.", 0) != 0)
            continue;
        const size_t dot = key.find('.', 6);
        const bool known = drakan_input::ini::findKey(key.substr(6, dot - 6), key.substr(dot + 1)) != nullptr;
        if (!known)
            std::printf("settings field %s is not in the drakan_input.ini schema\n", key.c_str());
        CHECK(known);
    }
    SettingsStore st;
    st.loadFromText("", "");
    Settings s = st.loaded();
    const auto rejected = [&](const char* key, const char* value) {
        const std::string before = settingValue(s, key);
        CHECK(setSettingValue(s, key, value));
        const bool kept = settingValue(s, key) == before;
        if (!kept)
            std::printf("%s = %s was accepted\n", key, value);
        CHECK(kept);
    };
    rejected("input.gamepad.layout", "sideways");
    rejected("input.general.toggle_key", "F13");
    rejected("input.gamepad.debug_menu_combo", "L4");
    rejected("input.keyboard.directional_attack", "none");
    rejected("input.mouse.sensitivity_x", "1e999");
    rejected("input.mouse.camera_follow", "nan");
    rejected("input.general.capture_mouse", "maybe");
    rejected("input.gamepad.icon_bottom", "TOOLONG");
    rejected("input.gamepad.icon_bottom", "X:12");
    const auto written = [&](const char* key, const char* value, const char* expected) {
        CHECK(setSettingValue(s, key, value));
        CHECK_EQ(settingValue(s, key), std::string(expected));
    };
    written("input.gamepad.layout", "TWIN_STICK", "twin_stick");
    written("input.general.toggle_key", "f9", "F9");
    written("input.general.toggle_key", "none", "NONE");
    written("input.gamepad.debug_menu_combo", "r3+l3", "L3+R3");
    written("input.mouse.dragon_mode", "direct", "mouse");
    written("input.gamepad.icon_bottom", "x:3478d6", "X:3478D6");
    written("input.gamepad.icon_bottom", "Triangle", "TRIANGLE");
    written("input.gamepad.icon_start", "AUTO", "auto");
    for (const char* style :
         {"auto", "keyboard", "ps2", "ps3", "ps4", "ps5", "xbox", "xbox360", "switch", "stadia", "steam", "custom"})
        written("general.ui_prompts", style, style);
    rejected("general.ui_prompts", "dreamcast");
    written("input.mouse.bow_aim", "PS2", "native");
    written("input.keyboard.directional_attack", "Always", "always");
    // A value the game rejects in the file leaves the default, like the game.
    st.loadFromText("", "[gamepad]\nlayout = sideways\ndebug_menu_combo = L4\n[general]\ntoggle_key = F13\n");
    CHECK_EQ(st.loaded().controls.gamepadLayout, std::string("auto"));
    CHECK_EQ(st.loaded().controls.debugMenuCombo, std::string("L3+R3"));
    CHECK_EQ(st.loaded().controls.toggleKey, std::string("F10"));
    // The default file is the game's own (input/IniSchema.h).
    CHECK(std::string(builtinDefaultInputIni()) == drakan_input::ini::defaultIniText());
}

int main(int argc, char** argv) {
    {
        SettingsStore st;
        CHECK(!st.loaded().video.rayGlobalIllumination && !st.loaded().video.rayReflections);
        st.loadFromText("[video]\nmodern_water=1\nray_reflections=0\nray_shadows=1\nray_gi=1\n", "");
        CHECK(st.loaded().video.rayGlobalIllumination);
        CHECK(st.loaded().video.modernWater && !st.loaded().video.rayReflections && st.loaded().video.rayShadows);
        auto n = st.loaded();
        n.video.modernWater = false;
        n.video.rayReflections = true;
        n.video.rayShadows = false;
        n.video.rayGlobalIllumination = false;
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.modern_water") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.ray_reflections") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(!next.loaded().video.modernWater && next.loaded().video.rayReflections &&
              !next.loaded().video.rayShadows);
        CHECK(std::find(keys.begin(), keys.end(), "video.ray_shadows") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.ray_gi") != keys.end());
        CHECK(!next.loaded().video.rayGlobalIllumination);
    }
    {
        // Living foliage: off by default, round-trips through the ini, strength is read as a float.
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(st.loaded().video.foliageWind == "off" && st.loaded().video.foliageWindStrength == 1.0f);
        // An ini written before the choice existed (1 = on) means grass and leaves.
        st.loadFromText("[video]\nfoliage_wind=1\nfoliage_wind_strength=1.5\n", "");
        CHECK(st.loaded().video.foliageWind == "all" && st.loaded().video.foliageWindStrength == 1.5f);
        for (const char* m : {"off", "grass", "all", "classic"}) {
            SettingsStore one;
            one.loadFromText(std::string("[video]\nfoliage_wind=") + m + "\n", "");
            CHECK(one.loaded().video.foliageWind == m);
        }
        {
            SettingsStore zero;
            zero.loadFromText("[video]\nfoliage_wind=0\n", "");
            CHECK(zero.loaded().video.foliageWind == "off");
        }
        auto n = st.loaded();
        n.video.foliageWind = "grass";
        n.video.foliageWindStrength = 0.5f;
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.foliage_wind") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.foliage_wind_strength") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().video.foliageWind == "grass" && next.loaded().video.foliageWindStrength == 0.5f);
    }
    {
        // Terrain detail and cliff textures are off by default; the strength is a float.
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(!st.loaded().video.terrainDetail && !st.loaded().video.terrainCliffs &&
              st.loaded().video.terrainDetailStrength == 1.0f);
        st.loadFromText("[video]\nterrain_detail=0\nterrain_cliffs=1\nterrain_detail_strength=1.5\n", "");
        CHECK(!st.loaded().video.terrainDetail && st.loaded().video.terrainCliffs &&
              st.loaded().video.terrainDetailStrength == 1.5f);
        auto n = st.loaded();
        n.video.terrainDetail = true;
        n.video.terrainDetailStrength = 0.5f;
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.terrain_detail") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.terrain_detail_strength") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.terrain_cliffs") == keys.end());
        std::string a, b;
        st.render(n, a, b);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().video.terrainDetail && next.loaded().video.terrainCliffs &&
              next.loaded().video.terrainDetailStrength == 0.5f);
    }
    {
        // Vertex processing: auto by default, the three values round-trip, anything else keeps the value, and the
        // change is applied live (no restart).
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(st.loaded().video.vertexProcessing == "auto");
        st.loadFromText("[video]\nvertex_processing = GPU\n", "");
        CHECK(st.loaded().video.vertexProcessing == "gpu");
        st.loadFromText("[video]\nvertex_processing = auto\n", "");
        CHECK(st.loaded().video.vertexProcessing == "auto");
        st.loadFromText("[video]\nvertex_processing = fastest\n", "");
        CHECK(st.loaded().video.vertexProcessing == "auto");
        auto n = st.loaded();
        n.video.vertexProcessing = "gpu";
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.vertex_processing") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        CHECK(a.find("vertex_processing") != std::string::npos);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().video.vertexProcessing == "gpu");
        CHECK(HostCaps{}.restartKeys.count("video.vertex_processing") == 0);
    }
    {
        // Model detail: defaults, floats round-trip through the ini, 1 is the original.
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(st.loaded().video.lodDistance == 4.0f && st.loaded().video.drawDistance == 1.0f);
        st.loadFromText("[video]\nlod_distance=1\ndraw_distance=2.5\n", "");
        CHECK(st.loaded().video.lodDistance == 1.0f && st.loaded().video.drawDistance == 2.5f);
        auto n = st.loaded();
        n.video.lodDistance = 8.0f;
        n.video.drawDistance = 1.5f;
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.lod_distance") != keys.end());
        CHECK(std::find(keys.begin(), keys.end(), "video.draw_distance") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().video.lodDistance == 8.0f && next.loaded().video.drawDistance == 1.5f);
        // The draw distance taper: on by default, round-trips through the ini.
        CHECK(st.loaded().video.drawDistanceTaper);
        n.video.drawDistanceTaper = false;
        keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.draw_distance_taper") != keys.end());
        st.render(n, a, b);
        SettingsStore tapered;
        tapered.loadFromText(a, b);
        CHECK(!tapered.loaded().video.drawDistanceTaper);
        tapered.loadFromText("[video]\ndraw_distance_taper=1\n", "");
        CHECK(tapered.loaded().video.drawDistanceTaper);
    }
    {
        // Polygon near-plane clip: on by default, round-trips through the ini.
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(st.loaded().video.polyNearClip);
        st.loadFromText("[video]\npoly_near_clip=0\n", "");
        CHECK(!st.loaded().video.polyNearClip);
        auto n = st.loaded();
        n.video.polyNearClip = true;
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "video.poly_near_clip") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().video.polyNearClip);
    }
    {
        // CPU cores (cpu_affinity): automatic by default, text is normalised, a mask round-trips through the ini.
        SettingsStore st;
        st.loadFromText("", "");
        CHECK(st.loaded().general.cpuAffinity == "auto");
        st.loadFromText("[general]\ncpu_affinity = 0xFFF\n", "");
        CHECK(st.loaded().general.cpuAffinity == "0xfff");
        st.loadFromText("[general]\ncpu_affinity =  \n", "");
        CHECK(st.loaded().general.cpuAffinity == "auto");
        auto n = st.loaded();
        n.general.cpuAffinity = "cores:8";
        auto keys = changedKeys(st.loaded(), n);
        CHECK(std::find(keys.begin(), keys.end(), "general.cpu_affinity") != keys.end());
        std::string a, b;
        st.render(n, a, b);
        CHECK(a.find("cores:8") != std::string::npos);
        SettingsStore next;
        next.loadFromText(a, b);
        CHECK(next.loaded().general.cpuAffinity == "cores:8");
    }
    testMipBiasMode();
    testCombatAndFovSettings();
    testInventoryScreen();
    testPauseMenu();
    testIssueReporting();
    testDualWield();
    testDebugMenu();
    testSaveAndTitleMenus();
    testIniDoc();
    testDefaults();
    testLoad();
    testWorldRate();
    testSaveMinimalDiff();
    testTextSizes();
    testAmbientOcclusion();
    testUiFont();
    testBindings();
    testControllerSchemes();
    testRebindConflicts();
    testFileIo();
    testInputSchema();
    testRealFiles(argc, argv);
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
