#pragma once

#include <cstdint>

namespace lightspeed {

class HighResolutionClock {
public:
    static bool initialize() noexcept;

    static std::uint64_t now() noexcept;

    static std::uint64_t frequency() noexcept;

    static double ticksToMilliseconds(
        std::uint64_t ticks
    ) noexcept;
};

}