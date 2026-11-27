#pragma once

#include "FrameRecord.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace lightspeed {

class FrameRecordBuffer {
public:
    static constexpr std::size_t Capacity = 32768;
    static constexpr std::size_t IndexMask = Capacity - 1;

    static_assert(
        (Capacity & (Capacity - 1)) == 0,
        "Capacity must be a power of two."
    );

    static_assert(
        std::atomic<std::uint64_t>::is_always_lock_free,
        "Lightspeed requires lock-free 64-bit atomics."
    );

    bool tryPush(const FrameRecord& record) noexcept {
        const auto writeIndex =
            m_writeIndex.load(std::memory_order_relaxed);

        const auto readIndex =
            m_readIndex.load(std::memory_order_acquire);

        if (writeIndex - readIndex >= Capacity) {
            m_droppedRecords.fetch_add(
                1,
                std::memory_order_relaxed
            );
            return false;
        }

        m_records[writeIndex & IndexMask] = record;

        m_writeIndex.store(
            writeIndex + 1,
            std::memory_order_release
        );

        return true;
    }

    bool tryPop(FrameRecord& output) noexcept {
        const auto readIndex =
            m_readIndex.load(std::memory_order_relaxed);

        const auto writeIndex =
            m_writeIndex.load(std::memory_order_acquire);

        if (readIndex == writeIndex) {
            return false;
        }

        output = m_records[readIndex & IndexMask];

        m_readIndex.store(
            readIndex + 1,
            std::memory_order_release
        );

        return true;
    }

    std::uint64_t getDroppedRecordCount() const noexcept {
        return m_droppedRecords.load(
            std::memory_order_relaxed
        );
    }

private:
    std::array<FrameRecord, Capacity> m_records{};

    alignas(64) std::atomic<std::uint64_t> m_writeIndex{0};
    alignas(64) std::atomic<std::uint64_t> m_readIndex{0};

    std::atomic<std::uint64_t> m_droppedRecords{0};
};

}