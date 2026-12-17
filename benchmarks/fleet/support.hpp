#pragma once
#include "simulation/region_clock.hpp"
#include <optional>

namespace ngen::fleet {
// Separate destination-side fairness fixture. One damaged hull, two spare
// berths and two supply places. The host owns eligibility, committed stock
// and transfer identities; this gate does not authorize a durable transfer.
enum class Arrival : std::uint8_t { none, reinforcement, supply };
struct Support {
    unsigned hull{80}, ships{}, parts{};
    bool operator==(const Support &) const = default;
};
class Destination {
  public:
    // Call once per completed region step with at most one immediate offer.
    // A bad or refused offer is not deferred and cannot undo repair.
    [[nodiscard]] std::optional<Error> advance(region::Time stamp, Arrival offer) {
        if (stamp.flight <= last_ || stamp.flight.value - last_.value != 2)
            return Error::order;
        last_ = stamp.flight;
        if (stamp.rules_due() && state_.hull < 100)
            ++state_.hull;
        if (offer == Arrival::none)
            return {};
        if (offer != Arrival::reinforcement && offer != Arrival::supply)
            return Error::invalid;
        if (!stamp.rules_due())
            return Error::busy;
        auto &used = offer == Arrival::reinforcement ? state_.ships : state_.parts;
        if (used == 2)
            return Error::capacity;
        ++used;
        return {};
    }
    [[nodiscard]] Support state() const { return state_; }

  private:
    Support state_{};
    Tick last_{};
};
} // namespace ngen::fleet
