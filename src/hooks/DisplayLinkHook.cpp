#include <Geode/Geode.hpp>
#include <Geode/modify/CCDisplayLinkDirector.hpp>

#include "../core/Profiler.hpp"
#include "../platform/windows/HighResolutionClock.hpp"

using namespace geode::prelude;

class $modify(
    LightspeedDisplayLinkDirector,
    CCDisplayLinkDirector
) {
    static void onModify(auto&) {
        lightspeed::Profiler::initialize();
    }

    void mainLoop() {
        const auto startTicks =
            lightspeed::HighResolutionClock::now();

        // Always preserve the original Geometry Dash loop.
        if (startTicks == 0) {
            CCDisplayLinkDirector::mainLoop();
            return;
        }

        CCDisplayLinkDirector::mainLoop();

        const auto endTicks =
            lightspeed::HighResolutionClock::now();

        lightspeed::Profiler::recordFrame(
            startTicks,
            endTicks
        );
    }
};