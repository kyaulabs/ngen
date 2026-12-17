#pragma once
#include "manifest.hpp"
#include "net/replication/channel.hpp"
#include "physics/world.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace ngen::fleet {
struct Activity {
    std::uint64_t decisions{}, moves{}, launches{}, absorbed{}, losses{};
    bool operator==(const Activity &) const = default;
};
struct Totals {
    std::size_t primaries{}, fighters{}, statics{}, live_pulses{};
    std::uint64_t steps{}, sweeps{}, hits{}, misses{}, prior_owner_hits{}, replacements{};
    std::uint64_t ship_contacts{}, object_contacts{}, ship_rebounds{}, object_rebounds{};
    std::uint64_t views{}, bytes{};
    double distance{};
    bool operator==(const Totals &) const = default;
};

// Single owner, allocated once on the heap. Any failed invariant ends the run;
// neither the native world nor a partial step may be used as a measurement.
class Scenario {
  public:
    explicit Scenario(Density density, std::uint32_t seed = reference_seed);
    // Hold stops automatic refills for drain checks outside the reference run.
    enum class Refill : std::uint8_t { automatic, hold };
    void step(Refill refill = Refill::automatic); // One region step, two native quanta.
    // Ten places per pilot slot, including pulses from previous generations.
    [[nodiscard]] Result<std::monostate> fire(physics::BodyId source) { return launch(source, 0); }
    // Views follow their primary slot. The reference roster fills all places.
    [[nodiscard]] Result<std::monostate> observe(physics::BodyId primary);
    [[nodiscard]] const Totals &totals() const { return totals_; }
    [[nodiscard]] const Activity &activity(std::size_t slot) const {
        return pilots_.at(slot).activity;
    }
    [[nodiscard]] physics::BodyState state(std::size_t slot) const;

  private:
    struct Pilot {
        physics::BodyId body{}, stop{};
        physics::Box start{};
        Activity activity{};
        unsigned hull{}, shield{}, phase{};
        float intent{};
    };
    struct Pulse {
        physics::BodyId source;
        std::array<double, 3> point;
    };
    [[nodiscard]] Result<std::monostate> launch(physics::BodyId source, unsigned elapsed);
    void resolve(Refill refill);
    void replace_losses();
    void publish();
    struct Observer {
        std::size_t slot{craft};
        std::uint64_t controlled{};
        std::optional<net::replication::Sender> channel;
    };
    std::array<Observer, recipients> observers_{};
    std::array<Pulse, projectiles> pulses_{};
    std::unique_ptr<physics::World> world_;
    std::array<Pilot, craft> pilots_{};
    Totals totals_{};
};
} // namespace ngen::fleet
