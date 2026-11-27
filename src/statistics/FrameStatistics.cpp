#include "FrameStatistics.hpp"

#include "../platform/windows/HighResolutionClock.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace geode::prelude;

namespace lightspeed {

namespace {

double meanTicks(
    const std::vector<std::uint64_t>& values
) {
    if (values.empty()) {
        return 0.0;
    }

    long double total = 0.0L;

    for (const auto value : values) {
        total += static_cast<long double>(value);
    }

    return static_cast<double>(
        total / static_cast<long double>(values.size())
    );
}

double percentileTicks(
    const std::vector<std::uint64_t>& sortedValues,
    double percentile
) {
    if (sortedValues.empty()) {
        return 0.0;
    }

    const auto count = sortedValues.size();

    const auto index = static_cast<std::size_t>(
        std::ceil(percentile * static_cast<double>(count))
    ) - 1;

    return static_cast<double>(
        sortedValues[std::min(index, count - 1)]
    );
}

double slowestOnePercentMeanTicks(
    const std::vector<std::uint64_t>& sortedValues
) {
    if (sortedValues.empty()) {
        return 0.0;
    }

    const std::size_t slowCount = std::max<std::size_t>(
        1,
        (sortedValues.size() + 99) / 100
    );

    long double total = 0.0L;

    for (
        auto it = sortedValues.end() -
            static_cast<std::ptrdiff_t>(slowCount);
        it != sortedValues.end();
        ++it
    ) {
        total += static_cast<long double>(*it);
    }

    return static_cast<double>(
        total / static_cast<long double>(slowCount)
    );
}

double toMilliseconds(
    double ticks,
    std::uint64_t frequency
) {
    if (frequency == 0) {
        return 0.0;
    }

    return ticks * 1000.0 /
        static_cast<double>(frequency);
}

}

void FrameStatistics::report(
    std::vector<std::uint64_t>& intervals,
    std::vector<std::uint64_t>& durations,
    std::uint64_t droppedThisWindow,
    std::uint64_t frequency
) {
    if (intervals.empty()) {
        log::info(
            "Lightspeed: waiting for complete frame intervals | "
            "dropped this window: {}",
            droppedThisWindow
        );

        durations.clear();
        return;
    }

    std::sort(intervals.begin(), intervals.end());
    std::sort(durations.begin(), durations.end());

    const double averageIntervalTicks = meanTicks(intervals);

    const double p95IntervalTicks =
        percentileTicks(intervals, 0.95);

    const double p99IntervalTicks =
        percentileTicks(intervals, 0.99);

    const double slowestOnePercentTicks =
        slowestOnePercentMeanTicks(intervals);

    const double averageLoopDurationTicks =
        meanTicks(durations);

    const double p95LoopDurationTicks =
        percentileTicks(durations, 0.95);

    const double observedRate =
        averageIntervalTicks > 0.0
            ? static_cast<double>(frequency) /
                averageIntervalTicks
            : 0.0;

    const double onePercentLow =
        slowestOnePercentTicks > 0.0
            ? static_cast<double>(frequency) /
                slowestOnePercentTicks
            : 0.0;

    const char* quality =
        droppedThisWindow == 0
            ? "complete"
            : "INCOMPLETE: telemetry records dropped";

    log::info(
        "Lightspeed profiler [{}]: "
        "{} intervals | observed rate {:.1f}/s | "
        "1% low {:.1f}/s | "
        "interval avg {:.3f} ms | P95 {:.3f} ms | "
        "P99 {:.3f} ms | "
        "mainLoop avg {:.3f} ms | mainLoop P95 {:.3f} ms | "
        "dropped {}",
        quality,
        intervals.size(),
        observedRate,
        onePercentLow,
        toMilliseconds(averageIntervalTicks, frequency),
        toMilliseconds(p95IntervalTicks, frequency),
        toMilliseconds(p99IntervalTicks, frequency),
        toMilliseconds(averageLoopDurationTicks, frequency),
        toMilliseconds(p95LoopDurationTicks, frequency),
        droppedThisWindow
    );

    intervals.clear();
    durations.clear();
}

}