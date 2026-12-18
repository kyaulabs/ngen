#pragma once
#include "scenario.hpp"
#include "support.hpp"
#include <stdexcept>

namespace ngen::fleet {
struct Trial {
    explicit Trial(Density density) : scene(density) {}
    Scenario scene;
    Destination port;
    std::uint64_t refused_shots{}, refused_views{};

    void step(unsigned rounds, region::Scale scale = region::Scale::full) {
        if (rounds > 1024)
            throw std::invalid_argument("unbounded fleet pressure");
        for (unsigned round = 0; round < rounds; ++round) {
            for (std::size_t i = 0; i < craft; ++i) {
                if (scene.fire(scene.state(i).id) != Result<std::monostate>{Error::capacity})
                    throw std::runtime_error("expected full projectile bank");
                ++refused_shots;
            }
            if (scene.observe(scene.state(1).id) != Result<std::monostate>{Error::capacity})
                throw std::runtime_error("expected full observer roster");
            ++refused_views;
        }
        scene.step();
        const auto tick = scene.totals().steps;
        const auto offer = tick == 120 || tick == 420  ? Arrival::supply
                           : tick == 60 || tick == 600 ? Arrival::reinforcement
                                                       : Arrival::none;
        if (port.advance({{tick}, scale}, offer))
            throw std::runtime_error("closed fleet delivery refused");
    }

    // After measurement only. Include initial staggered shots and launches by retired hulls.
    void drain() {
        std::uint64_t accepted{};
        for (std::size_t i = 0; i < craft; ++i)
            accepted += scene.activity(i).launches;
        for (unsigned step = 0; step < region_hz; ++step)
            scene.step(Scenario::Refill::hold);
        const auto &t = scene.totals();
        if (t.live_pulses != 0 || t.hits + t.misses != accepted)
            throw std::runtime_error("unaccounted fleet damage");
    }
};
} // namespace ngen::fleet
