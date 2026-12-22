#pragma once
// A growing block of bytes that small records are appended to: the renderer's record queue (gs_gsr_bridge.cpp, about
// 20,000 GIF packets a frame) and the DMA chain being gathered (PS2Memory::gatherDmaChain). append() is a bounds test
// and a copy; inserting at the end of a std::vector costs more than copying such a piece. The block keeps its size
// when it is cleared, and new space is not zeroed.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

namespace ps2x {
class ByteLog {
public:
    ByteLog() = default;
    ByteLog(ByteLog&& other) noexcept { swap(other); }
    ByteLog& operator=(ByteLog&& other) noexcept {
        swap(other);
        return *this;
    }

    bool empty() const noexcept { return m_size == 0; }
    size_t size() const noexcept { return m_size; }
    size_t capacity() const noexcept { return m_capacity; }
    uint8_t* data() noexcept { return m_block.get(); }
    const uint8_t* data() const noexcept { return m_block.get(); }
    void clear() noexcept { m_size = 0; }
    void swap(ByteLog& other) noexcept {
        m_block.swap(other.m_block);
        std::swap(m_size, other.m_size);
        std::swap(m_capacity, other.m_capacity);
    }

    // `from` must not point into this block.
    void append(const void* from, size_t bytes) {
        if (bytes == 0)
            return;
        std::memcpy(extend(bytes), from, bytes);
    }
    // Makes room for `bytes` more bytes, counts them as appended and returns where they go; the caller writes them.
    uint8_t* extend(size_t bytes) {
        if (bytes > m_capacity - m_size)
            grow(bytes);
        uint8_t* const at = m_block.get() + m_size;
        m_size += bytes;
        return at;
    }

private:
    void grow(size_t bytes) {
        const size_t need = m_size + bytes, capacity = need + need / 2 + 4096;
        std::unique_ptr<uint8_t[]> block(new uint8_t[capacity]);
        if (m_size)
            std::memcpy(block.get(), m_block.get(), m_size);
        m_block = std::move(block);
        m_capacity = capacity;
    }

    std::unique_ptr<uint8_t[]> m_block;
    size_t m_size = 0, m_capacity = 0;
};
} // namespace ps2x
