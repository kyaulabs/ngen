#pragma once
#include "core/values.hpp"
#include "world/coordinates/position.hpp"
#include <array>
#include <cstddef>
#include <memory>
#include <span>

namespace ngen::physics {
struct BodyId {
    std::uint32_t slot{};
    std::uint64_t generation{}, world{};
    auto operator<=>(const BodyId &) const = default;
};
struct Box {
    std::array<float, 3> half_extent_metres{1, 1, 1};
    std::array<double, 3> position_metres{};
    double mass_kg{1000};
    bool dynamic{true};
};
struct InitialMotion {
    std::array<float, 4> rotation_xyzw{0, 0, 0, 1};
    std::array<float, 3> velocity_mps{}, angular_velocity_rps{};
    bool operator==(const InitialMotion &) const = default;
};
struct BodyState {
    BodyId id;
    Tick tick;
    std::array<double, 3> position_metres{};
    std::array<float, 4> rotation_xyzw{0, 0, 0, 1};
    std::array<float, 3> velocity_mps{}, angular_velocity_rps{};
    double mass_kg{};
    coordinates::FrameStamp frame;
};
// One owner thread, bounded CPU-only local contact domain. Returned states own
// their values; native handles and mutable body storage never escape.
class World {
  public:
    static constexpr std::size_t body_capacity = 128; // Default, including ordinary Flight.
    static constexpr std::size_t max_body_capacity = 6000;
    static constexpr unsigned ticks_per_second = 60;
    // Buffered domains put a rebounding shell around each dynamic box. Its
    // dimensions do not contribute to mass or inertia. No compound hulls.
    enum class Contact : std::uint8_t { solid, buffered };
    static constexpr float buffer_metres = .08F;
    [[nodiscard]] static Result<std::unique_ptr<World>>
    create(coordinates::Position origin = {}, Tick initial_tick = {},
           Contact contact = Contact::solid, std::size_t body_limit = body_capacity);
    ~World();
    World(const World &) = delete;
    World &operator=(const World &) = delete;
    // Initial motion affects only the newly created body, never an existing one.
    [[nodiscard]] Result<BodyId> add_box(const Box &description, const InitialMotion &motion = {});
    // Admit a stationary, axis-aligned dynamic box only if its entire shell
    // clears the world-space bounds of every live body. Conservative: busy
    // can include empty corners of a rotated neighbour's bounds.
    [[nodiscard]] Result<BodyId> add_clear_box(const Box &description);
    // Retire an unconstrained dynamic body at the owner barrier. Reusing its
    // slot creates a new generation; no pending impulse survives retirement.
    [[nodiscard]] Result<std::monostate> retire(BodyId id);
    // Restore a dynamic body from motion in the wider local coordinate envelope.
    // This does not widen authored box admission or World::rebase.
    [[nodiscard]] Result<BodyId> restore_box(const Box &description, const InitialMotion &motion);
    // Two identical touching box sections along X, one rigid body. The box
    // position and mass identify the whole hull; a section is at most 500 m long.
    [[nodiscard]] Result<BodyId> add_two_section_hull(const Box &section);
    // Keep two centers of mass at the declared distance. Owned by the World.
    [[nodiscard]] Result<std::monostate> constrain_distance(BodyId a, BodyId b, float metres);
    // Native pair contact from the last successful physics step.
    [[nodiscard]] Result<bool> in_contact(BodyId a, BodyId b) const;
    // Owner barrier only. Native solver state is NOT a file or wire format.
    // Restore only exact trusted output from this executable, into a fresh
    // world with identical tick, topology, insertion order and body settings.
    // The host must verify provenance, integrity and layout before calling.
    [[nodiscard]] Result<std::size_t> save_solver(std::span<unsigned char> output) const;
    [[nodiscard]] Result<std::monostate>
    restore_trusted_solver(std::span<const unsigned char> state);
    // Accumulate a next-step wrench. Reject commands that would hit native
    // speed/spin clamps, rather than silently discarding accepted impulse.
    [[nodiscard]] Result<std::monostate> apply(BodyId id, std::array<float, 3> force_newtons,
                                               std::array<float, 3> torque_newton_metres = {});
    // Co-moving payload changes mass/inertia without an impulse. Existing
    // pending forces must still fit the native motion envelope at the new mass.
    [[nodiscard]] Result<std::monostate> set_mass(BodyId id, double kilograms);
    // A native update-capacity failure closes this domain; it is not rolled
    // back or published as a successful step.
    [[nodiscard]] Result<Tick> step();
    [[nodiscard]] Result<coordinates::Frame> frame() const;
    // A synchronous translation at the current owner-thread tick barrier. No
    // simulation step, frame velocity change or native body replacement.
    [[nodiscard]] Result<coordinates::Frame> rebase(coordinates::FrameStamp expected,
                                                    coordinates::Position origin);
    [[nodiscard]] Result<BodyState> state(BodyId id) const;

  private:
    struct Impl;
    explicit World(std::unique_ptr<Impl> impl);
    enum class Placement : std::uint8_t { authored, restored, clear };
    [[nodiscard]] Result<BodyId> add_shape(const Box &description, bool two_sections,
                                           const InitialMotion &motion,
                                           Placement placement = Placement::authored);
    std::unique_ptr<Impl> impl_;
};
} // namespace ngen::physics
