#pragma once
#include "world/coordinates/position.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace ngen::travel {
class Journey;
}

namespace ngen::navigation {
struct VesselDefinition {
    std::array<float, 3> half_extent_metres{2, 1, 1};
    double mass_kg{1000};
    std::array<float, 3> maximum_force_newtons{6000, 6000, 6000};
    std::array<float, 3> maximum_torque_newton_metres{2000, 2000, 2000};
    float maximum_speed_mps{100}, maximum_angular_speed_rps{.5F};
};
struct StaticBox {
    std::array<float, 3> half_extent_metres{1, 1, 1};
    std::array<double, 3> position_metres{}; // Relative to the site's origin.
};
// Supplied by the application, not by the pilot. Game policy is checked by the caller.
struct Route {
    coordinates::Position source, destination;
    std::uint32_t duration_ticks{};
    std::uint64_t collision_revision{};
};
struct CollisionSite {
    coordinates::Position origin;
    std::uint64_t revision{};
    std::span<const StaticBox> obstacles;
};
struct Command {
    Tick tick;
    std::uint64_t sequence{};
};
enum class Mode : std::uint8_t { tactical, direct };
struct SetMode {
    Mode mode;
};
struct Pilot {
    // Normalized ship-local axes [-1, 1]; forward is -Z and up is +Y.
    std::array<float, 3> thrust{}, rotation{};
    bool brake{};
};
struct Destination {
    std::array<double, 3> position_metres; // In the current local frame; zero is the berth.
};
using Intent = std::variant<SetMode, Pilot, Destination>;
enum class Phase : std::uint8_t { local, entry, transit, exit, arrived };
struct LocalState {
    coordinates::Frame frame;
    std::array<double, 3> position_metres{};
    std::array<float, 4> rotation_xyzw{0, 0, 0, 1};
    std::array<float, 3> velocity_mps{}, angular_velocity_rps{};
    Mode mode{Mode::tactical};
};
struct Snapshot {
    Tick tick;
    Phase phase{Phase::local};
    std::uint64_t trip{};
    // Authored berth or route sample, not the local body's position.
    coordinates::Position route_position;
    std::optional<LocalState> local;
};

// One vessel, one active route, one owner thread (including reads and destruction).
// Snapshots are owned values. Commands have strictly increasing, nonzero sequences
// within the session; rejected admissions do not consume a sequence.
class Session {
  public:
    static constexpr unsigned ticks_per_second = 60;
    static constexpr std::size_t obstacle_capacity = 127;
    // Start at the initial route's source berth. Source obstacles are copied.
    [[nodiscard]] static Result<std::unique_ptr<Session>>
    create(const Route &initial_route, const VesselDefinition &vessel,
           std::span<const StaticBox> obstacles = {}, Tick initial_tick = {});
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;
    [[nodiscard]] Snapshot snapshot() const;
    // Stage intent for the next fixed tick; a tactical target persists until changed.
    [[nodiscard]] Result<std::monostate> submit(Command command, const Intent &intent);
    // At the current tick, arm only a settled tactical capture at the source berth.
    [[nodiscard]] Result<Snapshot> begin_from_berth(Command command, const Route &route);
    // Cancel at the current tick before commitment, keeping the source contact body.
    [[nodiscard]] Result<Snapshot> cancel(Command command, std::uint64_t trip);
    // Advance exactly one tick. Stepping from entry commits and retires the local body.
    [[nodiscard]] Result<Snapshot> step();
    // At the current tick, nullptr means not ready. A non-null site (even if empty)
    // is borrowed only here. Success admits a fresh native domain before publishing
    // arrival. A rejected site leaves the exit held, with no local contact body.
    [[nodiscard]] Result<Snapshot> arrive(Command command, std::uint64_t trip,
                                          const CollisionSite *site = nullptr);

  private:
    explicit Session(std::unique_ptr<travel::Journey> journey);
    std::unique_ptr<travel::Journey> journey_;
};
} // namespace ngen::navigation
