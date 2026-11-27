#include "Profiler.hpp"

#include "../capture/FrameRecord.hpp"
#include "../capture/FrameRecordBuffer.hpp"
#include "../platform/windows/HighResolutionClock.hpp"
#include "../statistics/FrameStatistics.hpp"
#include "../platform/windows/ProcessTelemetry.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/utils/async.hpp>
#include <arc/time/Sleep.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace geode::prelude;

namespace lightspeed {

namespace {

FrameRecordBuffer g_frameRecords;

std::atomic<bool> g_workerStop{false};
arc::TaskHandle g_workerHandle;

constexpr std::size_t MaxRecordsPerPoll = 8192;

void drainFrameRecords(
    std::vector<std::uint64_t>& intervals,
    std::vector<std::uint64_t>& durations,
    std::uint64_t& previousEndTicks,
    std::size_t maximumRecords
) {
    FrameRecord record{};

    std::size_t processed = 0;

    while (
        processed < maximumRecords &&
        g_frameRecords.tryPop(record)
    ) {
        ++processed;

        if (record.durationTicks > 0) {
            durations.push_back(record.durationTicks);
        }

        if (
            previousEndTicks != 0 &&
            record.endQpcTicks > previousEndTicks
        ) {
            intervals.push_back(
                record.endQpcTicks - previousEndTicks
            );
        }

        if (record.endQpcTicks > previousEndTicks) {
            previousEndTicks = record.endQpcTicks;
        }
    }
}

arc::Future<> profilerConsumer() {
    std::vector<std::uint64_t> intervals;
    std::vector<std::uint64_t> durations;

    intervals.reserve(65536);
    durations.reserve(65536);

    std::uint64_t previousEndTicks = 0;
    std::uint64_t previousDroppedCount = 0;

    const auto frequency = HighResolutionClock::frequency();

    auto nextReport =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(1);

    while (!g_workerStop.load(std::memory_order_acquire)) {
        drainFrameRecords(
            intervals,
            durations,
            previousEndTicks,
            MaxRecordsPerPoll
        );

        const auto now = std::chrono::steady_clock::now();

        if (now >= nextReport) {
            const auto droppedNow =
                g_frameRecords.getDroppedRecordCount();

            const auto droppedThisWindow =
                droppedNow - previousDroppedCount;

            previousDroppedCount = droppedNow;

            FrameStatistics::report(
                intervals,
                durations,
                droppedThisWindow,
                frequency
            );
            ProcessTelemetry::report();

            nextReport = now + std::chrono::seconds(1);
        }

        co_await arc::sleep(asp::Duration::fromMillis(2));
    }

    // Drain any records that were queued before shutdown.
    drainFrameRecords(
        intervals,
        durations,
        previousEndTicks,
        FrameRecordBuffer::Capacity
    );

    log::info("Lightspeed profiler consumer finished.");
}

}

bool Profiler::initialize() {
    if (!HighResolutionClock::initialize()) {
        log::error(
            "Lightspeed: QPC initialization failed. "
            "Frame recording is disabled."
        );

        return false;
    }

    log::info(
        "Lightspeed: QPC initialized ({} counts/second).",
        HighResolutionClock::frequency()
    );

    g_workerStop.store(false, std::memory_order_release);

    g_workerHandle = geode::async::spawn(
        [] -> arc::Future<> {
            return profilerConsumer();
        }
    );

    g_workerHandle.setName("Lightspeed Profiler Consumer");

    GameEvent(GameEventType::Exiting)
        .listen([] {
            Profiler::shutdown();
        })
        .leak();

    log::info("Lightspeed profiler consumer started.");

    return true;
}

void Profiler::shutdown() {
    g_workerStop.store(true, std::memory_order_release);

    if (g_workerHandle.isValid()) {
        try {
            g_workerHandle.blockOn();
            log::info("Lightspeed profiler consumer stopped.");
        }
        catch (...) {
            log::error(
                "Lightspeed: error while waiting for "
                "the profiler consumer to stop."
            );
        }
    }
}

void Profiler::recordFrame(
    std::uint64_t startTicks,
    std::uint64_t endTicks
) noexcept {
    if (
        startTicks == 0 ||
        endTicks <= startTicks
    ) {
        return;
    }

    const FrameRecord record{
        endTicks,
        endTicks - startTicks
    };

    g_frameRecords.tryPush(record);
}

}