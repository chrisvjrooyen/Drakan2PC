#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Last value written to each 32-bit EE I/O register (0x10000000, 64 KB) and GS privileged register (0x12000000, 8 KB).
// A DMA start reads 15 to 20 of them, so both ranges are flat tables; any other address goes to a hash map.
class IoRegisterFile {
public:
    IoRegisterFile() : m_slots(kIoSlots + kGsSlots) {}

    void clear() {
        m_slots.assign(kIoSlots + kGsSlots, Slot{});
        m_other.clear();
    }

    // The register, which counts as written from here on.
    uint32_t& operator[](uint32_t address) {
        const size_t index = slotIndex(address);
        if (index == kNoSlot)
            return m_other[address];
        m_slots[index].written = 1u;
        return m_slots[index].value;
    }

    // The register, or null when nothing has written it yet.
    uint32_t* find(uint32_t address) {
        const size_t index = slotIndex(address);
        if (index == kNoSlot) {
            const auto it = m_other.find(address);
            return it == m_other.end() ? nullptr : &it->second;
        }
        return m_slots[index].written != 0u ? &m_slots[index].value : nullptr;
    }

    // The value, 0 when nothing has written the register yet.
    uint32_t value(uint32_t address) const {
        const size_t index = slotIndex(address);
        if (index == kNoSlot) {
            const auto it = m_other.find(address);
            return it == m_other.end() ? 0u : it->second;
        }
        return m_slots[index].value;
    }

private:
    struct Slot {
        uint32_t value = 0u;
        uint32_t written = 0u;
    };

    static constexpr uint32_t kIoBase = 0x10000000u;
    static constexpr uint32_t kIoBytes = 0x10000u;
    static constexpr uint32_t kGsBase = 0x12000000u;
    static constexpr uint32_t kGsBytes = 0x2000u;
    static constexpr size_t kIoSlots = kIoBytes / 4u;
    static constexpr size_t kGsSlots = kGsBytes / 4u;
    static constexpr size_t kNoSlot = ~size_t{0};

    static size_t slotIndex(uint32_t address) {
        if ((address & 3u) != 0u)
            return kNoSlot;
        if (address - kIoBase < kIoBytes)
            return (address - kIoBase) >> 2u;
        if (address - kGsBase < kGsBytes)
            return kIoSlots + ((address - kGsBase) >> 2u);
        return kNoSlot;
    }

    std::vector<Slot> m_slots;
    std::unordered_map<uint32_t, uint32_t> m_other;
};
