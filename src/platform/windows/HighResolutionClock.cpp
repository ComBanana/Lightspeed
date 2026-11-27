#include "HighResolutionClock.hpp"

#include <Windows.h>

namespace lightspeed {

namespace {

std::uint64_t g_frequency = 0;

}

bool HighResolutionClock::initialize() noexcept {
    LARGE_INTEGER frequency{};

    if (!::QueryPerformanceFrequency(&frequency)) {
        return false;
    }

    if (frequency.QuadPart <= 0) {
        return false;
    }

    g_frequency = static_cast<std::uint64_t>(
        frequency.QuadPart
    );

    return true;
}

std::uint64_t HighResolutionClock::now() noexcept {
    LARGE_INTEGER counter{};

    if (!::QueryPerformanceCounter(&counter)) {
        return 0;
    }

    return static_cast<std::uint64_t>(
        counter.QuadPart
    );
}

std::uint64_t HighResolutionClock::frequency() noexcept {
    return g_frequency;
}

double HighResolutionClock::ticksToMilliseconds(
    std::uint64_t ticks
) noexcept {
    if (g_frequency == 0) {
        return 0.0;
    }

    return static_cast<double>(ticks) * 1000.0 /
        static_cast<double>(g_frequency);
}

}