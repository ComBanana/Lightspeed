
#include "ProcessTelemetry.hpp"
#include "HighResolutionClock.hpp"

#include <Geode/Geode.hpp>
#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lightspeed {

namespace {

struct ThreadUsage {
    DWORD threadId;
    double cpuPercent;
};

std::uint64_t g_previousCpuTime = 0;
std::uint64_t g_previousQpc = 0;
bool g_hasPreviousSample = false;

std::unordered_map<DWORD, std::uint64_t> g_previousThreadCpuTimes;

std::uint64_t fileTimeToUint64(const FILETIME& value) noexcept {
    ULARGE_INTEGER result{};
    result.LowPart = value.dwLowDateTime;
    result.HighPart = value.dwHighDateTime;
    return result.QuadPart;
}

std::vector<ThreadUsage> sampleThreads(
    double elapsedSeconds,
    std::uint32_t& observedThreadCount
) {
    std::vector<ThreadUsage> usage;
    std::unordered_set<DWORD> activeThreadIds;

    observedThreadCount = 0;

    HANDLE snapshot = ::CreateToolhelp32Snapshot(
        TH32CS_SNAPTHREAD,
        0
    );

    if (snapshot == INVALID_HANDLE_VALUE) {
        return usage;
    }

    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);

    if (::Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != ::GetCurrentProcessId()) {
                continue;
            }

            ++observedThreadCount;
            activeThreadIds.insert(entry.th32ThreadID);

            HANDLE thread = ::OpenThread(
                THREAD_QUERY_LIMITED_INFORMATION,
                FALSE,
                entry.th32ThreadID
            );

            if (thread == nullptr) {
                continue;
            }

            FILETIME creationTime{};
            FILETIME exitTime{};
            FILETIME kernelTime{};
            FILETIME userTime{};

            const BOOL success = ::GetThreadTimes(
                thread,
                &creationTime,
                &exitTime,
                &kernelTime,
                &userTime
            );

            ::CloseHandle(thread);

            if (!success) {
                continue;
            }

            const std::uint64_t currentCpuTime =
                fileTimeToUint64(kernelTime) +
                fileTimeToUint64(userTime);

            const auto previous =
                g_previousThreadCpuTimes.find(entry.th32ThreadID);

            if (previous != g_previousThreadCpuTimes.end()) {
                const std::uint64_t previousCpuTime = previous->second;

                if (
                    elapsedSeconds > 0.0 &&
                    currentCpuTime >= previousCpuTime
                ) {
                    const std::uint64_t elapsedCpu =
                        currentCpuTime - previousCpuTime;

                    const double cpuSeconds =
                        static_cast<double>(elapsedCpu) / 10000000.0;

                    const double cpuPercent =
                        (cpuSeconds / elapsedSeconds) * 100.0;

                    usage.push_back({
                        entry.th32ThreadID,
                        cpuPercent
                    });
                }
            }

            g_previousThreadCpuTimes[entry.th32ThreadID] =
                currentCpuTime;

        } while (::Thread32Next(snapshot, &entry));
    }

    ::CloseHandle(snapshot);

    for (auto it = g_previousThreadCpuTimes.begin();
         it != g_previousThreadCpuTimes.end();) {
        if (activeThreadIds.find(it->first) == activeThreadIds.end()) {
            it = g_previousThreadCpuTimes.erase(it);
        } else {
            ++it;
        }
    }

    std::sort(
        usage.begin(),
        usage.end(),
        [](const ThreadUsage& a, const ThreadUsage& b) {
            return a.cpuPercent > b.cpuPercent;
        }
    );

    return usage;
}

}

void ProcessTelemetry::report() noexcept {
    FILETIME creationTime{};
    FILETIME exitTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};

    if (!::GetProcessTimes(
        ::GetCurrentProcess(),
        &creationTime,
        &exitTime,
        &kernelTime,
        &userTime
    )) {
        return;
    }

    const std::uint64_t currentCpuTime =
        fileTimeToUint64(kernelTime) +
        fileTimeToUint64(userTime);

    const std::uint64_t currentQpc =
        HighResolutionClock::now();

    if (currentQpc == 0) {
        return;
    }

    const std::uint64_t frequency =
        HighResolutionClock::frequency();

    if (frequency == 0) {
        return;
    }

    double elapsedSeconds = 0.0;

    if (g_hasPreviousSample && currentQpc > g_previousQpc) {
        const std::uint64_t elapsedQpc =
            currentQpc - g_previousQpc;

        elapsedSeconds =
            static_cast<double>(elapsedQpc) /
            static_cast<double>(frequency);
    }

    double cpuCores = 0.0;
    double cpuPercent = 0.0;

    if (
        g_hasPreviousSample &&
        elapsedSeconds > 0.0 &&
        currentCpuTime >= g_previousCpuTime
    ) {
        const std::uint64_t elapsedCpu =
            currentCpuTime - g_previousCpuTime;

        const double cpuSeconds =
            static_cast<double>(elapsedCpu) / 10000000.0;

        cpuCores = cpuSeconds / elapsedSeconds;

        DWORD processorCount =
            ::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

        if (processorCount == 0) {
            processorCount = 1;
        }

        cpuPercent =
            (cpuCores / static_cast<double>(processorCount)) * 100.0;
    }

    g_previousCpuTime = currentCpuTime;
    g_previousQpc = currentQpc;
    g_hasPreviousSample = true;

    std::uint32_t threadCount = 0;

    const std::vector<ThreadUsage> threadUsage =
        sampleThreads(elapsedSeconds, threadCount);

    PROCESS_MEMORY_COUNTERS_EX memoryInfo{};
    memoryInfo.cb = sizeof(memoryInfo);

    if (!::GetProcessMemoryInfo(
        ::GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memoryInfo),
        sizeof(memoryInfo)
    )) {
        return;
    }

    constexpr double BytesPerMegabyte = 1024.0 * 1024.0;

    const double workingSetMB =
        static_cast<double>(memoryInfo.WorkingSetSize) /
        BytesPerMegabyte;

    const double privateMB =
        static_cast<double>(memoryInfo.PrivateUsage) /
        BytesPerMegabyte;

    geode::log::info(
        "[Telemetry] CPU: {:.1f}% total ({:.2f} cores) | "
        "Working Set: {:.1f} MB | Private: {:.1f} MB | "
        "Threads: {}",
        cpuPercent,
        cpuCores,
        workingSetMB,
        privateMB,
        threadCount
    );

    if (!threadUsage.empty()) {
        std::ostringstream threadSummary;
        threadSummary << std::fixed << std::setprecision(1);

        const std::size_t maxThreads =
            std::min<std::size_t>(5, threadUsage.size());

        for (std::size_t i = 0; i < maxThreads; ++i) {
            if (i > 0) {
                threadSummary << " | ";
            }

            threadSummary
                << "TID " << threadUsage[i].threadId
                << ": " << threadUsage[i].cpuPercent << "%";
        }

        geode::log::info(
            "[Thread CPU] Top {}: {}",
            maxThreads,
            threadSummary.str()
        );
    }
}

}
