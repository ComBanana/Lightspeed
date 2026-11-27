#define WIN32_LEAN_AND_MEAN

#include <Windows.h>

#include <Geode/Geode.hpp>
#include <Geode/modify/CCDisplayLinkDirector.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/utils/async.hpp>
#include <arc/time/Sleep.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace geode::prelude;

namespace {

    // Initialized once before the hook starts recording.
    std::int64_t g_qpcFrequency = 0;

    std::atomic<bool> g_workerStop{false};
    arc::TaskHandle g_workerHandle;

    struct FrameRecord {
        std::uint64_t endQpcTicks = 0;
        std::uint64_t durationTicks = 0;
    };

    // Single producer: Geometry Dash's mainLoop hook.
    // Single consumer: Lightspeed's background statistics task.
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
            const std::uint64_t writeIndex =
                m_writeIndex.load(std::memory_order_relaxed);

            const std::uint64_t readIndex =
                m_readIndex.load(std::memory_order_acquire);

            if (writeIndex - readIndex >= Capacity) {
                m_droppedRecords.fetch_add(
                    1,
                    std::memory_order_relaxed
                );
                return false;
            }

            const std::size_t slot =
                static_cast<std::size_t>(writeIndex & IndexMask);

            m_records[slot] = record;

            m_writeIndex.store(
                writeIndex + 1,
                std::memory_order_release
            );

            return true;
        }

        bool tryPop(FrameRecord& output) noexcept {
            const std::uint64_t readIndex =
                m_readIndex.load(std::memory_order_relaxed);

            const std::uint64_t writeIndex =
                m_writeIndex.load(std::memory_order_acquire);

            if (readIndex == writeIndex) {
                return false;
            }

            const std::size_t slot =
                static_cast<std::size_t>(readIndex & IndexMask);

            output = m_records[slot];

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

    FrameRecordBuffer g_frameRecords;

    constexpr std::size_t MaxRecordsPerPoll = 8192;

    double ticksToMilliseconds(double ticks) {
        return ticks * 1000.0 /
            static_cast<double>(g_qpcFrequency);
    }

    double meanTicks(const std::vector<std::uint64_t>& values) {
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

            // Main-loop execution duration.
            if (record.durationTicks > 0) {
                durations.push_back(record.durationTicks);
            }

            // Time between successive main-loop completions.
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

    void reportStatistics(
        std::vector<std::uint64_t>& intervals,
        std::vector<std::uint64_t>& durations,
        std::uint64_t& previousDroppedCount
    ) {
        const std::uint64_t droppedNow =
            g_frameRecords.getDroppedRecordCount();

        const std::uint64_t droppedThisWindow =
            droppedNow - previousDroppedCount;

        previousDroppedCount = droppedNow;

        if (intervals.empty()) {
            log::info(
                "Lightspeed profiler: waiting for complete frame "
                "intervals | dropped this window: {}",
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
                ? static_cast<double>(g_qpcFrequency) /
                    averageIntervalTicks
                : 0.0;

        const double onePercentLow =
            slowestOnePercentTicks > 0.0
                ? static_cast<double>(g_qpcFrequency) /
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
            ticksToMilliseconds(averageIntervalTicks),
            ticksToMilliseconds(p95IntervalTicks),
            ticksToMilliseconds(p99IntervalTicks),
            ticksToMilliseconds(averageLoopDurationTicks),
            ticksToMilliseconds(p95LoopDurationTicks),
            droppedThisWindow
        );

        intervals.clear();
        durations.clear();
    }

    arc::Future<> profilerConsumer() {
        std::vector<std::uint64_t> intervals;
        std::vector<std::uint64_t> durations;

        // Allocations and sorting happen only on the consumer.
        intervals.reserve(65536);
        durations.reserve(65536);

        std::uint64_t previousEndTicks = 0;
        std::uint64_t previousDroppedCount = 0;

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
                reportStatistics(
                    intervals,
                    durations,
                    previousDroppedCount
                );

                nextReport = now + std::chrono::seconds(1);
            }

            // Cooperatively yield to Geode's async runtime.
            co_await arc::sleep(asp::Duration::fromMillis(2));
        }

        // Consume records that were already queued when shutdown began.
        drainFrameRecords(
            intervals,
            durations,
            previousEndTicks,
            FrameRecordBuffer::Capacity
        );
    }

    void stopProfilerConsumer() {
        g_workerStop.store(true, std::memory_order_release);

        if (g_workerHandle.isValid()) {
            try {
                // GameEvent::Exiting runs on the game side, not
                // inside Geode's async runtime.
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

    void startProfilerConsumer() {
        g_workerStop.store(false, std::memory_order_relaxed);

        g_workerHandle = geode::async::spawn(
            [] -> arc::Future<> {
                return profilerConsumer();
            }
        );

        g_workerHandle.setName(
            "Lightspeed Profiler Consumer"
        );

        // Geode fires this before static destructors during game exit.
        GameEvent(GameEventType::Exiting)
            .listen([] {
                stopProfilerConsumer();
            })
            .leak();

        log::info("Lightspeed profiler consumer started.");
    }

}

class $modify(
    LightspeedDisplayLinkDirector,
    CCDisplayLinkDirector
) {
    static void onModify(auto&) {
        LARGE_INTEGER frequency{};

        if (
            !::QueryPerformanceFrequency(&frequency) ||
            frequency.QuadPart <= 0
        ) {
            log::error(
                "Lightspeed: QPC initialization failed. "
                "Frame recording is disabled."
            );
            return;
        }

        g_qpcFrequency = frequency.QuadPart;

        log::info(
            "Lightspeed: QPC initialized ({} counts/second).",
            g_qpcFrequency
        );

        startProfilerConsumer();
    }

    void mainLoop() {
        // Preserve original behavior if QPC is unavailable.
        if (g_qpcFrequency <= 0) {
            CCDisplayLinkDirector::mainLoop();
            return;
        }

        LARGE_INTEGER start{};

        if (!::QueryPerformanceCounter(&start)) {
            CCDisplayLinkDirector::mainLoop();
            return;
        }

        // Run the original Geometry Dash loop exactly once.
        CCDisplayLinkDirector::mainLoop();

        LARGE_INTEGER end{};

        if (
            !::QueryPerformanceCounter(&end) ||
            end.QuadPart < start.QuadPart
        ) {
            return;
        }

        const FrameRecord record{
            static_cast<std::uint64_t>(end.QuadPart),
            static_cast<std::uint64_t>(
                end.QuadPart - start.QuadPart
            )
        };

        // Never wait for the consumer.
        g_frameRecords.tryPush(record);

        static std::atomic_flag reportedFirstInvocation =
            ATOMIC_FLAG_INIT;

        if (
            !reportedFirstInvocation.test_and_set(
                std::memory_order_relaxed
            )
        ) {
            const double elapsedMs =
                ticksToMilliseconds(
                    static_cast<double>(record.durationTicks)
                );

            log::info(
                "Lightspeed: mainLoop hook invoked. "
                "First call duration: {:.3f} ms (wall-clock).",
                elapsedMs
            );
        }
    }
};