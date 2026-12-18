#pragma once
#include "soak.hpp"
#include <algorithm>
#include <exception>
#include <ostream>
#include <thread>
#include <vector>

namespace ngen::fleet::screen {
using Digest = std::array<unsigned char, 32>;
struct Memory {
    long rss{}, peak{};
    std::size_t allocated{}, mapped{};
};
// Only the release phase changes. Both lanes always advance two flight quanta.
using Quantum = std::chrono::duration<std::int64_t, std::ratio<1, flight_hz>>;
struct Sample {
    region::Clock::Elapsed deadline, end, work;
    Totals totals;
    Memory usage;
    Digest state;
};
struct Lane {
    Quantum phase{};
    std::thread::id owner;
    std::exception_ptr error;
    std::uint64_t world{}, resolved{};
    std::vector<Sample> samples;
};

// Compare the admitted prefix only. Report every lane against its own offers.
inline void summarize(std::ostream &out, const std::array<Lane, 2> &lanes, unsigned offers) {
    const auto &[a, b] = lanes;
    if (!a.world || !b.world || a.world == b.world)
        throw std::runtime_error("missing independent region");
    for (std::size_t i = 0; i < std::min(a.samples.size(), b.samples.size()); ++i)
        if (a.samples[i].totals != b.samples[i].totals || a.samples[i].state != b.samples[i].state)
            throw std::runtime_error("local regions diverged");
    out << "owners=" << (a.owner == b.owner ? 1 : 2) << '\n';
    for (unsigned id = 0; id < lanes.size(); ++id) {
        const auto &lane = lanes[id];
        const auto late =
            std::ranges::count_if(lane.samples, [](const Sample &s) { return s.end > s.deadline; });
        out << "lane=" << id << " late=" << late << " unserved=" << offers - lane.samples.size()
            << " resolved=" << lane.resolved << " world=" << lane.world << '\n';
    }
}
} // namespace ngen::fleet::screen
