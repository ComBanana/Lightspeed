#pragma once

#include <cstdint>

namespace lightspeed {

class Profiler {
public:
    static bool initialize();

    static void shutdown();

    static void recordFrame(
        std::uint64_t startTicks,
        std::uint64_t endTicks
    ) noexcept;
};

}