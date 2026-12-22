// runtime/ps2_chain_buffers.h: the block a DMA chain copy travels in. Small blocks are plain allocations, large ones
// are reused after release(), the contents are always exactly the bytes given, and the pool is bounded.
// runtime/byte_log.h: the block a chain (and the renderer's record queue) is gathered in, against a vector.
// runtime/ps2_address.h: which addresses the gatherer may read from main RAM without the general translation.
#include "runtime/byte_log.h"
#include "runtime/ps2_bus_cuts.h"
#include "runtime/ps2_address.h"
#include "runtime/ps2_chain_buffers.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <thread>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}
std::vector<uint8_t> pattern(size_t size, uint8_t seed) {
    std::vector<uint8_t> bytes(size);
    for (size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<uint8_t>(seed + i * 7u);
    return bytes;
}

void byteLog() {
    std::mt19937 random(7);
    ps2x::ByteLog log, other;
    std::vector<uint8_t> model, otherModel;
    bool same = true;
    for (unsigned i = 0; i < 40000; ++i) {
        const auto piece = pattern(random() % 5 ? random() % 40 : random() % 9000, static_cast<uint8_t>(random()));
        if (random() % 3) {
            log.append(piece.data(), piece.size());
        } else if (!piece.empty()) {
            std::memcpy(log.extend(piece.size()), piece.data(), piece.size());
        }
        model.insert(model.end(), piece.begin(), piece.end());
        if (random() % 97 == 0) { // as the renderer's worker takes the queue
            log.swap(other);
            model.swap(otherModel);
        }
        if (random() % 211 == 0) {
            const size_t capacity = log.capacity();
            log.clear();
            model.clear();
            same &= log.empty() && log.capacity() == capacity;
        }
        same &= log.size() == model.size() && log.empty() == model.empty();
        if (i % 50 == 0 && !model.empty())
            same &= std::memcmp(log.data(), model.data(), model.size()) == 0;
    }
    same &= other.size() == otherModel.size() &&
            (otherModel.empty() || std::memcmp(other.data(), otherModel.data(), otherModel.size()) == 0);
    ps2x::ByteLog moved(std::move(log));
    same &= moved.size() == model.size();
    check(same, "a byte log holds what a vector would after the same appends, swaps and clears");
}

void directRam() {
    // What PS2Memory::translateAddress does with an address, for the windows that need no TLB.
    const auto translated = [](uint32_t a) {
        if (a >= 0x20000000u && a < 0x40000000u)
            return a & PS2_RAM_MASK;
        if (a >= 0x80000000u && a < 0xC0000000u)
            return a & 0x1FFFFFFFu;
        return a;
    };
    bool right = true, reaches = true;
    for (const uint32_t window : {0u, 0x20000000u, 0x30000000u, 0x40000000u, 0x70000000u, 0x80000000u, 0xA0000000u,
                                  0xC0000000u, 0xE0000000u, 0xF0000000u})
        for (const uint32_t low : {0u, 16u, 0x100000u, 0x1ABCDE0u, PS2_RAM_SIZE - 32u, PS2_RAM_SIZE - 16u, PS2_RAM_SIZE,
                                   0x2000010u, 0x10003000u, 0x0FFFFFF0u})
            for (const uint32_t bytes : {16u, 32u, 4096u, 0xFFFF0u}) {
                const uint32_t address = window + low;
                const uint32_t offset = Ps2DirectRamOffset(address, bytes);
                const bool ram = address < 0x40000000u || (address >= 0x80000000u && address < 0xC0000000u);
                if (offset != kPs2NotDirectRam)
                    right &= ram && !ps2IsScratchpadAddress(address) && offset == translated(address) &&
                             offset + bytes <= PS2_RAM_SIZE;
                else if (ram && (address & 0x1FFFFFFFu) + bytes <= PS2_RAM_SIZE)
                    reaches = false;
            }
    check(right, "a direct offset is the translated address and the block lies in main RAM");
    check(reaches, "every plain main RAM block takes the short way");
}
} // namespace

void scratchAt() {
    std::vector<uint8_t> block(PS2_SCRATCHPAD_SIZE);
    bool same = Ps2ScratchAt(PS2_SCRATCHPAD_BASE, 4) == nullptr; // off: no block set
    g_ps2ScratchDirect = block.data();
    for (uint32_t bytes : {1u, 2u, 4u, 8u, 16u})
        for (uint32_t addr = PS2_SCRATCHPAD_BASE - 64; addr < PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE + 64; ++addr) {
            const bool inside = addr >= PS2_SCRATCHPAD_BASE && addr < PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE;
            const uint8_t* expected =
                inside && addr % bytes == 0 ? block.data() + (addr - PS2_SCRATCHPAD_BASE) : nullptr;
            same &= Ps2ScratchAt(addr, bytes) == expected;
        }
    for (uint32_t addr : {0u, 0x00100000u, 0x10003000u, 0x12001000u, 0x80000000u, 0xF0000000u, 0xFFFFFFF0u})
        same &= Ps2ScratchAt(addr, 4) == nullptr; // the mirrors of the scratchpad take the general way
    g_ps2ScratchDirect = nullptr;
    check(same, "the short way to the scratchpad gives aligned accesses inside it, nothing else");
}

int main() {
    using namespace ps2x_chain_buffers;
    byteLog();
    directRam();
    scratchAt();
    Pool& p = pool();
    p.enabled = true; // whatever PS2X_DMA_CHAIN_POOL says in the test environment

    // Small blocks: exact contents, never pooled.
    const auto small = pattern(1000, 3);
    auto a = copyOf(small.data(), small.size());
    check(a == small, "small block has the bytes given");
    release(a);
    check(a == small && p.free.empty() && p.reused.load() == 0, "a small block is not taken by release");

    // Large blocks: handed back, then reused for a block that fits, with the new contents only.
    const auto large = pattern(kMinPooled + 5000, 11);
    auto b = copyOf(large.data(), large.size());
    check(b == large, "large block has the bytes given");
    const uint8_t* storage = b.data();
    release(b);
    check(b.empty() && b.capacity() == 0 && p.free.size() == 1, "a large block is taken by release");
    const auto next = pattern(kMinPooled + 100, 99);
    auto c = copyOf(next.data(), next.size());
    check(c == next && c.data() == storage && p.reused.load() == 1 && p.free.empty(), "the released block is reused");
    // A block that does not fit stays in the pool and a new one is allocated.
    release(c);
    const auto bigger = pattern(4 * kMinPooled, 42);
    auto d = copyOf(bigger.data(), bigger.size());
    check(d == bigger && p.free.size() == 1 && p.reused.load() == 1, "a block that is too small is not reused");
    // The most recently returned block that fits is taken.
    release(d);
    auto e = copyOf(next.data(), next.size());
    check(e == next && e.capacity() >= 4 * kMinPooled && p.free.size() == 1, "the latest fitting block is taken first");
    release(e);

    // Bounded: more blocks than kMaxBuffers are left to their owners.
    std::vector<std::vector<uint8_t>> many;
    for (size_t i = 0; i < kMaxBuffers + 8; ++i)
        many.emplace_back(kMinPooled, static_cast<uint8_t>(i));
    for (auto& block : many)
        release(block);
    check(p.free.size() == kMaxBuffers, "the pool holds at most kMaxBuffers blocks");
    size_t kept = 0;
    for (const auto& block : many)
        kept += block.capacity() != 0;
    check(kept == 10, "blocks the pool refused stay with the caller"); // 2 were in the pool already

    // Off: nothing is pooled, contents unchanged.
    p.enabled = false;
    auto f = copyOf(large.data(), large.size());
    const uint64_t reusedBefore = p.reused.load();
    release(f);
    check(f == large && p.reused.load() == reusedBefore, "a disabled pool neither reuses nor takes blocks");
    p.enabled = true;

    // Two threads producing and returning blocks: contents stay intact (run under a race detector when available).
    const uint64_t chainsBefore = p.chains.load();
    auto worker = [&](uint8_t seed) {
        for (unsigned i = 0; i < 2000; ++i) {
            const auto source = pattern(kMinPooled + (i % 7) * 1000, static_cast<uint8_t>(seed + i));
            auto block = copyOf(source.data(), source.size());
            if (block != source)
                ++failures;
            release(block);
        }
    };
    std::thread first(worker, uint8_t(1)), second(worker, uint8_t(101));
    first.join();
    second.join();
    check(p.chains.load() == chainsBefore + 4000, "every copy is counted");
    check(p.free.size() <= kMaxBuffers && p.bytes <= kMaxBytes, "the pool stays within its limits");

    if (failures == 0)
        std::printf("chain_buffers: all checks passed (%llu blocks reused)\n",
                    static_cast<unsigned long long>(p.reused.load()));
    return failures ? 1 : 0;
}
