#pragma once

#include <cstdint>
#include <vector>

namespace lightspeed {

class FrameStatistics {
public:
    static void report(
        std::vector<std::uint64_t>& intervals,
        std::vector<std::uint64_t>& durations,
        std::uint64_t droppedThisWindow,
        std::uint64_t frequency
    );
};

}