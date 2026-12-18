#include "input/ControllerReports.h"

#include <algorithm>
#include <cstdlib>

namespace drakan_input {
namespace {

constexpr uint8_t kTriggerPress = 30; // of 255, as in ControllerMap.cpp and the XInput host

struct Bit {
    uint8_t mask;
    uint16_t button;
};

template <size_t N>
uint16_t buttonsOf(uint8_t value, const Bit (&bits)[N]) {
    uint16_t out = 0;
    for (const Bit& b : bits)
        if (value & b.mask)
            out |= b.button;
    return out;
}

float sonyAxis(uint8_t value) {
    return (static_cast<float>(value) - 127.5f) / 127.5f;
}

// p: the hat / face byte. The next one holds the shoulders; both pads share these two.
uint16_t sonyButtons(const uint8_t* p) {
    static constexpr uint16_t kHat[8] = {Pad::UP,   Pad::UP | Pad::RIGHT,  Pad::RIGHT, Pad::DOWN | Pad::RIGHT,
                                         Pad::DOWN, Pad::DOWN | Pad::LEFT, Pad::LEFT,  Pad::UP | Pad::LEFT};
    static constexpr Bit kFace[] = {
        {0x10, Pad::SQUARE}, {0x20, Pad::CROSS}, {0x40, Pad::CIRCLE}, {0x80, Pad::TRIANGLE}};
    static constexpr Bit kRest[] = {{0x01, Pad::L1},    {0x02, Pad::R1}, {0x10, Pad::SELECT},
                                    {0x20, Pad::START}, {0x40, Pad::L3}, {0x80, Pad::R3}};
    const uint8_t hat = p[0] & 15;
    return static_cast<uint16_t>((hat < 8 ? kHat[hat] : 0) | buttonsOf(p[0], kFace) | buttonsOf(p[1], kRest));
}

void sonySticks(const uint8_t* p, GamepadState& g) {
    g.lx = sonyAxis(p[0]);
    g.ly = -sonyAxis(p[1]);
    g.rx = sonyAxis(p[2]);
    g.ry = -sonyAxis(p[3]);
}

void sonyTriggers(uint8_t left, uint8_t right, GamepadState& g) {
    if (left > kTriggerPress)
        g.buttons |= Pad::L2;
    if (right > kTriggerPress)
        g.buttons |= Pad::R2;
}

} // namespace

LongReports::LongReports(uint16_t vendor, uint16_t product) {
    if (vendor == 0x054c && (product == 0x05c4 || product == 0x09cc))
        pads_ = Pads::DualShock4;
    else if (vendor == 0x054c && (product == 0x0ce6 || product == 0x0df2))
        pads_ = Pads::DualSense;
    else if (vendor == 0x057e && product == 0x2009)
        pads_ = Pads::SwitchPro;
}

bool LongReports::supports(uint16_t vendor, uint16_t product) {
    return LongReports(vendor, product).pads_ != Pads::None;
}

LongReports::Kind LongReports::read(const uint8_t* data, size_t size, GamepadState& state) {
    if (!size || pads_ == Pads::None)
        return Kind::Other;
    const uint8_t id = data[0];
    if (id == (pads_ == Pads::SwitchPro ? 0x3f : 0x01))
        return Kind::Short;
    GamepadState g;
    g.connected = true;
    if (pads_ == Pads::DualShock4) {
        // 0x11 .. 0x19 differ only in how much sound data follows; bit 7 of the next byte: controls included.
        if (id < 0x11 || id > 0x19 || size < 12 || !(data[1] & 0x80))
            return Kind::Other;
        sonySticks(data + 3, g);
        g.buttons = sonyButtons(data + 7);
        sonyTriggers(data[10], data[11], g);
    } else if (pads_ == Pads::DualSense) {
        if (id != 0x31 || size < 11)
            return Kind::Other;
        sonySticks(data + 2, g);
        g.buttons = sonyButtons(data + 9);
        sonyTriggers(data[6], data[7], g);
    } else {
        if ((id != 0x30 && id != 0x21) || size < 12)
            return Kind::Other;
        // By position, as everywhere: the bottom button (B) is Cross.
        static constexpr Bit kRight[] = {{0x01, Pad::SQUARE}, {0x02, Pad::TRIANGLE}, {0x04, Pad::CROSS},
                                         {0x08, Pad::CIRCLE}, {0x40, Pad::R1},       {0x80, Pad::R2}};
        static constexpr Bit kShared[] = {{0x01, Pad::SELECT}, {0x02, Pad::START}, {0x04, Pad::R3}, {0x08, Pad::L3}};
        static constexpr Bit kLeft[] = {{0x01, Pad::DOWN}, {0x02, Pad::UP}, {0x04, Pad::RIGHT},
                                        {0x08, Pad::LEFT}, {0x40, Pad::L1}, {0x80, Pad::L2}};
        g.buttons =
            static_cast<uint16_t>(buttonsOf(data[3], kRight) | buttonsOf(data[4], kShared) | buttonsOf(data[5], kLeft));
        const uint8_t* s = data + 6; // two sticks of two 12-bit values, +y = up
        const std::array<int, 4> raw = {s[0] | (s[1] & 15) << 8, s[1] >> 4 | s[2] << 4, s[3] | (s[4] & 15) << 8,
                                        s[4] >> 4 | s[5] << 4};
        constexpr int kMiddle = 2048, kCentreSpread = 400;
        constexpr float kTravel = 1300.0f; // the least a stick moves from its centre
        if (!centred_) {
            centred_ = true;
            for (size_t i = 0; i < raw.size(); ++i) // a stick held over while connecting is not at its centre
                centre_[i] = std::abs(raw[i] - kMiddle) <= kCentreSpread ? raw[i] : kMiddle;
        }
        const auto axis = [&](size_t i) {
            return std::clamp(static_cast<float>(raw[i] - centre_[i]) / kTravel, -1.0f, 1.0f);
        };
        g.lx = axis(0);
        g.ly = axis(1);
        g.rx = axis(2);
        g.ry = axis(3);
    }
    state = g;
    return Kind::Long;
}

} // namespace drakan_input
