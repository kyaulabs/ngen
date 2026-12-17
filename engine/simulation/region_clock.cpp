#include "region_clock.hpp"
#include <algorithm>

namespace ngen::region {
using namespace std::chrono_literals;
namespace {
constexpr unsigned slow_windows = 2, recovery_windows = 4;

bool valid(Scale scale) {
    return scale == Scale::full || scale == Scale::half || scale == Scale::quarter;
}
} // namespace

Result<bool> Clock::begin(Elapsed now) {
    if (pending_)
        return Error::busy;
    if (now < last_)
        return Error::order;
    const auto scale = published_.scale;
    if (!valid(scale))
        return Error::invalid;
    last_ = now;
    const auto period = 1s * static_cast<unsigned>(scale);
    // Work in thirtieths of a nanosecond so 30 intervals make exactly one second.
    // Clamp before multiplying. A second already exceeds two quarter-speed periods.
    const auto credit = phase_ + std::min<Elapsed>(now - start_, 1s) * 30;
    if (credit < period)
        return false;
    phase_ = credit >= 2 * period ? 0ns : credit - period;
    start_ = now;
    pending_ = true;
    return true;
}
Result<Time> Clock::finish(Elapsed now) {
    if (!pending_ || now < start_)
        return Error::order;
    last_ = now;
    pending_ = false;
    published_.flight.value += 2;
    if (adaptive_)
        observe(now - start_);
    return published_;
}

void Clock::observe(Elapsed work) {
    // A single four-second stall exceeds even the slowest 30-step budget.
    work_ += std::min<Elapsed>(work, 4s);
    if (!published_.rules_due())
        return;
    const auto divisor = static_cast<unsigned>(published_.scale);
    overloaded_ = work_ > 30 * 25ms * divisor && divisor < 4 ? overloaded_ + 1 : 0;
    headroom_ = divisor > 1 && work_ <= 30 * 20ms * (divisor / 2) ? headroom_ + 1 : 0;
    work_ = 0ns;
    if (overloaded_ == slow_windows || headroom_ == recovery_windows) {
        published_.scale =
            static_cast<Scale>(overloaded_ == slow_windows ? divisor * 2 : divisor / 2);
        start_ = last_; // The previous step ran before this scale was announced.
        phase_ = 0ns;
        overloaded_ = headroom_ = 0;
    }
}

Result<std::monostate> Playback::receive(Time stamp, Clock::Elapsed now) {
    if (now < last_)
        return Error::order;
    if (!valid(stamp.scale) || stamp.flight.value % 2 != 0)
        return Error::invalid;
    const auto previous = frames_.to.flight;
    if (ready_ && stamp.flight <= previous)
        return Error::stale;
    if (ready_ && stamp.scale != frames_.to.scale) {
        // A gap can hide a transition. Bound its earliest possible window
        // without assuming that it occurred on the last frame received.
        const auto prior = frames_.to.scale;
        const auto dwell = stamp.scale > prior ? slow_windows : recovery_windows;
        auto earliest = std::max(previous.value / 60 + 1, earliest_change_ + dwell);
        if (stamp.scale != Scale::half && prior != Scale::half)
            earliest += dwell;
        if (stamp.flight.value / 60 < earliest)
            return Error::invalid;
        earliest_change_ = earliest;
    }
    const bool adjacent = ready_ && stamp.flight.value - previous.value == 2;
    frames_ = {adjacent ? previous : stamp.flight, stamp, 1.0};
    last_ = received_ = now;
    ready_ = true;
    return std::monostate{};
}
Result<Blend> Playback::sample(Clock::Elapsed now) {
    if (!ready_)
        return Error::busy;
    if (now < last_)
        return Error::order;
    last_ = now;
    auto result = frames_;
    if (result.from != result.to.flight) {
        const auto elapsed = static_cast<double>((now - received_).count());
        result.alpha = std::min(1.0, elapsed * 30 / (1e9 * static_cast<unsigned>(result.to.scale)));
    }
    return result;
}
} // namespace ngen::region
