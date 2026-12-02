#pragma once
#include "flight/flight.hpp"
#include "net/protocol/pilot.hpp"
#include <optional>

namespace ngen::client {
namespace pilot = net::pilot;

struct Correction {
    std::size_t replayed{}, retired{};
    // Only compare positions at the same tick. A server catch-up has no sample.
    std::optional<double> metres;
};

// One owner thread, one authenticated lease and fixed frame. Pass snapshots
// only from the current admitted server. Replay is local; it never sends input.
class PilotPrediction {
  public:
    static constexpr std::size_t capacity = 64;
    [[nodiscard]] static Result<std::unique_ptr<PilotPrediction>>
    open(const pilot::Snapshot &snapshot, std::span<const physics::Box> obstacles = {});
    [[nodiscard]] Result<pilot::Input> predict(flight::Pilot intent);
    // New leases or frames require reopening. Same-lease snapshots retire all
    // elapsed ticks, including inputs the server never acknowledged.
    [[nodiscard]] Result<Correction> reconcile(const pilot::Snapshot &snapshot);
    // Presentation only. The pose is predicted; applied_sequence is confirmed.
    [[nodiscard]] pilot::Snapshot predicted() const;

  private:
    PilotPrediction(const pilot::Snapshot &baseline, std::span<const physics::Box> obstacles,
                    std::unique_ptr<flight::Flight> flight);
    const std::thread::id owner_{std::this_thread::get_id()};
    pilot::Snapshot baseline_;
    std::unique_ptr<flight::Flight> flight_;
    std::array<physics::Box, physics::World::body_capacity - 1> obstacles_{};
    std::array<pilot::Input, capacity> pending_{};
    std::size_t obstacle_count_{}, pending_count_{};
    std::uint64_t sequence_{};
};
} // namespace ngen::client
