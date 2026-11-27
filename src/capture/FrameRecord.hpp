#pragma once

#include <cstdint>

namespace lightspeed {

struct FrameRecord {
    std::uint64_t endQpcTicks = 0;
    std::uint64_t durationTicks = 0;
};

}