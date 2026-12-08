#pragma once
#include "physics/world.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>

namespace ngen::world {
struct FactoryIdentity {
    std::uint64_t factory{}, tender{}, mission{}, job{};
    bool operator==(const FactoryIdentity &) const = default;
};
struct FactorySite {
    FactoryIdentity identity;
    coordinates::Position origin;
    std::array<double, 3> tender_metres{};
};
struct FactoryDetail {
    std::uint64_t instance{};
    std::array<double, 3> factory_metres{}, tender_metres{};
    bool operator==(const FactoryDetail &) const = default;
};
struct FactoryView {
    FactoryIdentity identity;
    unsigned observers{};
    std::optional<FactoryDetail> detail;
    bool operator==(const FactoryView &) const = default;
};
struct Departure {
    std::uint64_t admission{}, instance{};
};

// One stationary factory with one stationary tender. The owner supplies current
// admissions from its interest boundary; these are not player-chosen identities.
// All calls and destruction belong to one thread. This class never owns stock,
// production progress or mission state, including while detailed.
class FactoryActivation {
  public:
    static constexpr unsigned capacity = 2;
    explicit FactoryActivation(FactorySite site);
    FactoryActivation(const FactoryActivation &) = delete;
    FactoryActivation &operator=(const FactoryActivation &) = delete;

    // An admission is nonzero and not reused for a later visit. Exact duplicate
    // arrivals while present return the same detail without taking another slot.
    [[nodiscard]] Result<FactoryView> enter(std::uint64_t admission);
    // A stale instance or absent admission changes nothing. The last departure
    // retires the native detail, keeping all durable identities intact.
    [[nodiscard]] Result<FactoryView> leave(Departure departure);
    [[nodiscard]] Result<FactoryView> view() const;

  private:
    const std::thread::id owner_{std::this_thread::get_id()};
    const FactorySite site_;
    std::array<std::uint64_t, capacity> observers_{};
    std::unique_ptr<physics::World> world_;
    std::optional<FactoryDetail> detail_;
};
} // namespace ngen::world
