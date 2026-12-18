// Controller mappings (input/ControllerMap.h) and button icons (input/ControllerIcons.h): the built-in database covers
// the common pads, raw DirectInput reports become the right buttons, and labels resolve per device. No hardware.
#include "input/Config.h"
#include "input/ControllerIcons.h"
#include "input/ControllerMap.h"
#include "input/ControllerReports.h"
#include "input/PadChoice.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace drakan_input;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                                                   \
        }                                                                                                              \
    } while (0)

namespace {

const ControllerDatabase& database() {
    static const ControllerDatabase db;
    return db;
}

uint16_t press(const ControllerMapping& m, size_t button) {
    RawPadState raw;
    raw.button.set(button);
    return m.apply(raw).buttons;
}

void testKnownPads() {
    CHECK(database().size() >= 300);
    const struct {
        uint16_t vendor, product;
        size_t bottom, right, left, top; // the DirectInput button numbers of the face buttons
    } pads[] = {
        {0x054c, 0x0ce6, 1, 2, 0, 3}, // DualSense
        {0x054c, 0x0df2, 1, 2, 0, 3}, // DualSense Edge
        {0x054c, 0x05c4, 1, 2, 0, 3}, // DualShock 4
        {0x054c, 0x09cc, 1, 2, 0, 3}, // DualShock 4 v2
        {0x18d1, 0x9400, 0, 1, 2, 3}, // Stadia
        {0x057e, 0x2009, 0, 1, 2, 3}, // Switch Pro: the bottom button (B) is Cross, as on every pad
        {0x2563, 0x0526, 0, 1, 3, 4}, // ShanWan, an unbranded pad
        {0x2563, 0x0523, 2, 1, 3, 0}, // ShanWan in PlayStation 2 order
    };
    for (const auto& p : pads) {
        const ControllerMapping* m = database().find(p.vendor, p.product);
        CHECK(m != nullptr);
        if (!m)
            continue;
        CHECK(press(*m, p.bottom) == Pad::CROSS && press(*m, p.right) == Pad::CIRCLE);
        CHECK(press(*m, p.left) == Pad::SQUARE && press(*m, p.top) == Pad::TRIANGLE);
        RawPadState raw;
        raw.hat[0] = 1 | 2;
        CHECK(m->apply(raw).buttons == (Pad::UP | Pad::RIGHT));
        raw = {};
        raw.axis[0] = -1.0f;
        raw.axis[1] = -0.5f; // the device's up
        CHECK(m->apply(raw).lx == -1.0f && m->apply(raw).ly == 0.5f);
    }
    CHECK(database().find(0x1234, 0x5678) == nullptr);
}

// A DualSense's triggers are whole axes that rest at -1 and read 0 until the first report.
void testTriggers() {
    const ControllerMapping* m = database().find(0x054c, 0x0ce6);
    CHECK(m != nullptr);
    if (!m)
        return;
    RawPadState raw;
    CHECK(m->apply(raw).buttons == 0); // nothing reported yet: not half pressed
    raw.axis[3] = raw.axis[4] = -1.0f;
    raw.axisSeen.set(3).set(4);
    CHECK(m->apply(raw).buttons == 0);
    raw.axis[3] = -0.5f;
    CHECK(m->apply(raw).buttons == Pad::L2);
    raw.axis[4] = 0.0f; // passing the centre still counts as pressed
    CHECK(m->apply(raw).buttons == (Pad::L2 | Pad::R2));
}

void testParse() {
    ControllerMapping m;
    CHECK(!m.parse("") && !m.parse("# comment") && !m.parse("xinput,XInput,a:b0,"));
    CHECK(!m.parse("030000004c050000e60c000000000000,PS5,a:b1,platform:Linux,"));
    CHECK(m.parse("030000004c050000e60c000000000000,PS5,a:b1,platform:Windows,\r"));
    CHECK(m.vendor == 0x054c && m.product == 0x0ce6 && m.name == "PS5");
    // Printed letters instead of positions: a / b and x / y change places.
    CHECK(m.parse("030000007e0500000920000000000000,N,a:b1,b:b0,hint:SDL_GAMECONTROLLER_USE_BUTTON_LABELS:=1,"));
    CHECK(press(m, 0) == Pad::CROSS && press(m, 1) == Pad::CIRCLE);
    // Half axes, inversion, sticks from buttons, and fields that are out of range.
    CHECK(m.parse("03000000341200007856000000000000,T,dpleft:-a0,dpright:+a0,righty:a1~,+leftx:b5,-leftx:b6,a:b999,"
                  "b:h0.0,x:a9,y:q1,start:,guide:b1,"));
    RawPadState raw;
    raw.axis[0] = -0.9f;
    raw.axis[1] = 0.25f;
    raw.button.set(6);
    const GamepadState g = m.apply(raw);
    CHECK(g.buttons == Pad::LEFT && g.ry == 0.25f && g.lx == -1.0f);
    // The player's own file wins over the built-in mapping.
    ControllerDatabase db;
    CHECK(db.addUserMappings("# mine\n03000000632500002605000000000000,Mine,a:b7,platform:Windows,\nbroken\n") == 1);
    const ControllerMapping* mine = db.find(0x2563, 0x0526);
    CHECK(mine && mine->name == "Mine" && press(*mine, 7) == Pad::CROSS);
}

void testGuess() {
    const ControllerMapping ps = ControllerMapping::guess({4, 12, 1});
    CHECK(press(ps, 1) == Pad::CROSS && press(ps, 9) == Pad::START && press(ps, 11) == Pad::R3);
    const ControllerMapping android = ControllerMapping::guess({4, 15, 1});
    CHECK(press(android, 0) == Pad::CROSS && press(android, 3) == Pad::SQUARE && press(android, 11) == Pad::START);
    RawPadState raw;
    raw.axis[3] = 1.0f;
    CHECK(ps.apply(raw).ry == -1.0f);
    const ControllerMapping six = ControllerMapping::guess({6, 12, 0});
    CHECK(six.apply(raw).ry == 0.0f);
    raw.axis[5] = 1.0f;
    CHECK(six.apply(raw).ry == -1.0f);
    CHECK(press(ControllerMapping::guess({2, 4, 0}), 9) == 0); // no button the device does not have
}

void testSteamIgnoreList() {
    const char* list = "0x054c/0x0ce6,0x057E/0x2009";
    CHECK(controllerIgnored(list, 0x054c, 0x0ce6) && controllerIgnored(list, 0x057e, 0x2009));
    CHECK(!controllerIgnored(list, 0x054c, 0x09cc) && !controllerIgnored("", 0x054c, 0x0ce6));
}

void testFamilies() {
    CHECK(iconSetOfDevice(0x054c, 0x0ce6, "") == IconSet::Ps5 && iconSetOfDevice(0x054c, 0x0df2, "") == IconSet::Ps5);
    CHECK(iconSetOfDevice(0x054c, 0x05c4, "") == IconSet::Ps4 && iconSetOfDevice(0x054c, 0x0268, "") == IconSet::Ps3);
    CHECK(iconSetOfDevice(0x057e, 0x2009, "") == IconSet::Switch);
    CHECK(iconSetOfDevice(0x18d1, 0x9400, "") == IconSet::Stadia);
    CHECK(iconSetOfDevice(0x045e, 0x028e, "") == IconSet::Xbox360 &&
          iconSetOfDevice(0x045e, 0x0b12, "") == IconSet::Xbox);
    CHECK(iconSetOfDevice(0x9999, 1, "Wireless PS4 pad") == IconSet::Ps4);
    CHECK(iconSetOfDevice(0x9999, 1, "Generic USB Joystick") == IconSet::Xbox);
    for (const char* name : {"xbox", "xbox360", "ps5", "ps4", "ps3", "ps2", "switch", "stadia", "steam"}) {
        IconSet set{};
        CHECK(iconSetFromName(name, &set) && std::string(iconSetName(set)) == name);
        for (const PadIcon& icon : iconsOf(set))
            CHECK(!icon.name.empty() && !icon.cap.empty() && icon.cap.size() <= 3);
    }
    const PadIcons nintendo = iconsOf(IconSet::Switch);
    CHECK(nintendo[kIconBottom].cap == "B" && nintendo[kIconRight].cap == "A" && nintendo[kIconL2].cap == "ZL");
}

void testLabels() {
    PadIcon icon = iconsOf(IconSet::Xbox)[kIconBottom];
    const uint32_t blue = iconsOf(IconSet::Xbox)[kIconLeft].rgb;
    CHECK(applyIconLabel("auto", icon) && icon.cap == "A" && applyIconLabel("", icon) && icon.cap == "A");
    CHECK(applyIconLabel(" x ", icon) && icon.cap == "X" && icon.rgb == blue);
    CHECK(applyIconLabel("y:3478d6", icon) && icon.cap == "Y" && icon.rgb == 0x3478D6);
    CHECK(applyIconLabel("triangle", icon) && icon.symbol == PadSymbol::Triangle && icon.name == "Triangle");
    const PadIcon kept = icon;
    for (const char* bad : {"LONG", "X:12", "X:GGGGGG", "\xC3\x84", ":3478D6", "A;"})
        CHECK(!applyIconLabel(bad, icon) && icon.cap == kept.cap && icon.symbol == kept.symbol);
}

void testActiveIcons() {
    setActiveController({});
    setIconConfig({});
    CHECK((*padIconsFor("auto"))[kIconBottom].cap == "A"); // nothing connected
    setActiveController({true, 0x054c, 0x0ce6, "DualSense"});
    CHECK((*padIconsFor("auto"))[kIconBottom].symbol == PadSymbol::Cross);
    CHECK((*padIconsFor("auto"))[kIconSelect].name == "Create");
    CHECK((*padIconsFor("xbox"))[kIconBottom].cap == "A"); // an explicit choice wins over the device
    const std::string ini = "[gamepad]\nicon_bottom = X ; printed here\nicon_right = Y\n"
                            "[controller 2563:0526]\nicons = switch\nicon_top = 4\n[menu]\nicon_left = Q\n";
    setIconConfig(IconConfig::parse(ini));
    CHECK((*padIconsFor("custom"))[kIconBottom].cap == "X" && (*padIconsFor("custom"))[kIconRight].cap == "Y");
    CHECK((*padIconsFor("custom"))[kIconLeft].symbol == PadSymbol::Square); // the rest as detected
    CHECK((*padIconsFor("auto"))[kIconBottom].symbol == PadSymbol::Cross);
    setActiveController({true, 0x2563, 0x0526, "pad"});
    const PadIcons own = *padIconsFor("auto");
    CHECK(own[kIconBottom].cap == "B" && own[kIconTop].cap == "4" && own[kIconL2].cap == "ZL");
    // The game's reader accepts the same file without a warning.
    Config c = Config::defaults();
    std::string warnings;
    Config::parse(ini.substr(0, ini.find("[menu]")), c, &warnings);
    CHECK(warnings.empty());
    Config::parse("[gamepad]\nicon_bottom = TOOLONG\n", c, &warnings);
    CHECK(warnings.find("bad button label") != std::string::npos);
    CHECK(isControllerSection("Controller 2563:0526") && !isControllerSection("controller") &&
          !isControllerSection("controller 2563-0526"));
    setActiveController({});
    setIconConfig({});
}

void testLongReports() {
    using Kind = LongReports::Kind;
    CHECK(LongReports::supports(0x054c, 0x09cc) && LongReports::supports(0x057e, 0x2009));
    CHECK(!LongReports::supports(0x18d1, 0x9400) && !LongReports::supports(0x045e, 0x0b13));
    GamepadState g;

    LongReports ds4(0x054c, 0x05c4);
    uint8_t a[78] = {0x11, 0xc0, 0, 255, 0, 128, 128, 0x20 | 1, 0x01 | 0x20, 0, 255, 0};
    CHECK(ds4.read(a, sizeof a, g) == Kind::Long && g.connected);
    CHECK(g.buttons == (Pad::CROSS | Pad::UP | Pad::RIGHT | Pad::L1 | Pad::START | Pad::L2));
    CHECK(g.lx == 1.0f && g.ly == 1.0f && std::fabs(g.rx) < 0.01f && std::fabs(g.ry) < 0.01f);
    a[1] = 0x40; // sound only
    CHECK(ds4.read(a, sizeof a, g) == Kind::Other && g.lx == 1.0f);
    const uint8_t brief[10] = {0x01};
    CHECK(ds4.read(brief, sizeof brief, g) == Kind::Short);
    a[1] = 0xc0;
    CHECK(ds4.read(a, 8, g) == Kind::Other && ds4.read(a, 0, g) == Kind::Other);

    LongReports dualSense(0x054c, 0x0ce6);
    const uint8_t b[78] = {0x31, 0, 128, 255, 0, 128, 0, 200, 0, 0x40 | 8, 0x80 | 0x10};
    CHECK(dualSense.read(b, sizeof b, g) == Kind::Long);
    CHECK(g.buttons == (Pad::CIRCLE | Pad::R3 | Pad::SELECT | Pad::R2)); // hat 8 = centred
    CHECK(g.ly == -1.0f && g.rx == -1.0f);

    LongReports pro(0x057e, 0x2009);
    // Sticks at 2000 / 2100 and 2048 / 2048, then the left one right and up.
    uint8_t c[49] = {0x30, 0, 0, 0x04 | 0x80, 0x02, 0x02, 0xd0, 0x47, 0x83, 0x00, 0x08, 0x80};
    CHECK(pro.read(c, sizeof c, g) == Kind::Long);
    CHECK(g.buttons == (Pad::CROSS | Pad::R2 | Pad::START | Pad::UP));
    CHECK(g.lx == 0.0f && g.ly == 0.0f && g.rx == 0.0f && g.ry == 0.0f);
    c[6] = 0xff, c[7] = 0xff, c[8] = 0xff;
    CHECK(pro.read(c, sizeof c, g) == Kind::Long && g.lx == 1.0f && g.ly == 1.0f && g.rx == 0.0f);
    const uint8_t simple[12] = {0x3f};
    CHECK(pro.read(simple, sizeof simple, g) == Kind::Short);
}

bool holds(const std::string& line, const char* field) {
    return line.find(std::string(",") + field + ",") != std::string::npos;
}

void testLinuxGuess() {
    // DualSense over Bluetooth with the kernel's driver: the top button (Triangle) is number 2.
    std::string m = guessLinuxMapping("050000004c050000e60c000000810000", "DualSense, pad", {6, 13, 1});
    CHECK(m.starts_with("050000004c050000e60c000000810000,DualSense  pad,") && m.ends_with(",platform:Linux,"));
    CHECK(holds(m, "a:b0") && holds(m, "y:b2") && holds(m, "x:b3") && holds(m, "rightx:a3") && holds(m, "dpup:h0.1"));
    CHECK(holds(m, "lefttrigger:a2") && holds(m, "righttrigger:a5") && !holds(m, "lefttrigger:b6"));
    m = guessLinuxMapping("050000007e0500000920000001800000", "Pro Controller", {4, 14, 1});
    CHECK(holds(m, "a:b0") && holds(m, "x:b3") && holds(m, "leftshoulder:b5") && holds(m, "righttrigger:b8"));
    m = guessLinuxMapping("030000006d0400001fc2000005030000", "xpad copy", {6, 11, 1});
    CHECK(holds(m, "x:b2") && holds(m, "start:b7") && holds(m, "righty:a4"));
    m = guessLinuxMapping("05000000d11800000094000000010000", "Stadia", {6, 19, 1}); // Bluetooth
    CHECK(holds(m, "x:b3") && holds(m, "start:b11") && holds(m, "lefttrigger:a5") && holds(m, "righttrigger:a4"));
    m = guessLinuxMapping("03000000790000000600000010010000", "Generic USB Joystick", {4, 12, 1});
    CHECK(holds(m, "a:b1") && holds(m, "lefttrigger:b6") && holds(m, "righty:a3"));
    CHECK(guessLinuxMapping("030000004c050000e60c000000810000", "DualSense Motion Sensors", {6, 13, 0}).empty());
    CHECK(guessLinuxMapping("03000000790000000600000010010000", "Two buttons", {2, 2, 0}).empty());
}

void testPadChoice() {
    GamepadState idle, pressed, stick;
    pressed.buttons = Pad::CROSS;
    stick.lx = 1.0f;
    CHECK(choosePad({{1, idle}, {2, idle}}, 0) == 0 && choosePad({{1, idle}, {2, idle}}, 2) == 1);
    CHECK(choosePad({{1, idle}, {2, stick}}, 1) == 1 && choosePad({{1, stick}, {2, stick}}, 1) == 0);
    CHECK(choosePad({{1, stick}, {2, pressed}}, 1) == 1 && choosePad({{1, pressed}, {2, pressed}}, 1) == 0);
    CHECK(choosePad({{3, idle}}, 1) == 0);
}

} // namespace

int main() {
    testLinuxGuess();
    testPadChoice();
    testLongReports();
    testKnownPads();
    testTriggers();
    testParse();
    testGuess();
    testSteamIgnoreList();
    testFamilies();
    testLabels();
    testActiveIcons();
    std::printf("controller_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
