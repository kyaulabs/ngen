#pragma once
#include "core/values.hpp"
#include <chrono>

namespace ngen::region {
// Values are interval multipliers, not multipliers of the physics dt.
enum class Scale : std::uint8_t { full = 1, half = 2, quarter = 4 };
struct Time {
    Tick flight;
    Scale scale{Scale::full};
    [[nodiscard]] bool rules_due() const { return flight.value != 0 && flight.value % 60 == 0; }
    bool operator==(const Time &) const = default;
};

// One owner. Pass monotonic elapsed time since starting this region, not UTC.
// A true begin reserves one step. Finish only after both flight quanta succeed;
// discard the domain on a failed simulation step. Poll transport independently.
class Clock {
  public:
    using Elapsed = std::chrono::nanoseconds;
    Clock() = default;
    // Pin a scale for closed comparisons; the default responds to sustained load.
    explicit Clock(Scale fixed) : published_{{}, fixed}, adaptive_(false) {}
    [[nodiscard]] Result<bool> begin(Elapsed now);
    [[nodiscard]] Result<Time> finish(Elapsed now);
    [[nodiscard]] Time published() const { return published_; }

  private:
    void observe(Elapsed work);
    Time published_{};
    Elapsed last_{}, start_{}, phase_{}, work_{};
    unsigned overloaded_{}, headroom_{};
    bool pending_{}, adaptive_{true};
};

// Client presentation for one trusted subscription. Discard on authority change.
// Blend consecutive completed frames over the newly announced interval.
struct Blend {
    Tick from;
    Time to;
    double alpha{};
    bool operator==(const Blend &) const = default;
};
class Playback {
  public:
    [[nodiscard]] Result<std::monostate> receive(Time stamp, Clock::Elapsed now);
    [[nodiscard]] Result<Blend> sample(Clock::Elapsed now);

  private:
    Blend frames_{};
    Clock::Elapsed received_{}, last_{};
    std::uint64_t earliest_change_{}; // Rules window, not client wall time.
    bool ready_{};
};
} // namespace ngen::region
