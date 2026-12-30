#pragma once
#include "fleet/soak.hpp"
#include <chrono>
#include <future>
#include <thread>

namespace ngen::test::region {
using Wall = std::chrono::steady_clock;
inline long long now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Wall::now().time_since_epoch())
        .count();
}

// A separate owner thread in the receiving process, not another process or a
// split combat domain. Keep the release grid fixed even after a late finish.
struct Boundary {
    struct Step {
        long long start{}, end{}, deadline{};
        fleet::Totals totals;
    };
    std::array<Step, std::size_t{3} * fleet::region_hz> steps{};
    std::uint64_t resolved{};
};

inline Boundary dense_boundary(std::promise<void> ready) {
    using namespace fleet;
    using namespace ngen::region;
    {
        auto warm = std::make_unique<Scenario>(Density::dense);
        for (unsigned i = 0; i < 2 * region_hz; ++i)
            warm->step();
    }
    auto trial = std::make_unique<Trial>(Density::dense);
    Boundary result;
    Playback playback;
    const auto origin = now_ns();
    for (unsigned i = 0; i < result.steps.size(); ++i) {
        auto &sample = result.steps[i];
        const auto release = origin + screen::deadline(i).count();
        sample.deadline = origin + screen::deadline(i + 1).count();
        std::this_thread::sleep_until(Wall::time_point{std::chrono::nanoseconds{release}});
        sample.start = now_ns();
        trial->step(0);
        const auto &t = trial->scene.totals();
        (void)std::get<std::monostate>(
            playback.receive({{t.steps}, Scale::full}, Clock::Elapsed{now_ns() - origin}));
        sample.end = now_ns();
        if (t.primaries != ships || t.fighters != escorts || t.statics != obstacles ||
            t.live_pulses != projectiles || t.bytes != t.views * view_bytes)
            throw std::runtime_error("incomplete receiver fleet");
        sample.totals = t;
        if (i == 4)
            ready.set_value();
    }
    trial->drain();
    const auto &done = trial->scene.totals();
    result.resolved = done.hits + done.misses;
    return result;
}
} // namespace ngen::test::region
