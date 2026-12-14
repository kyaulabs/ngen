#pragma once
#include "combat/arena.hpp"
#include "travel/system_manifest.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace ngen::security {
struct Boundary {
    Tick tick;
    std::uint64_t encounter{}, rules{};
    bool operator==(const Boundary &) const = default;
};
struct Control {
    std::uint64_t admission{};
    bool operator==(const Control &) const = default;
};
enum class Verdict : std::uint8_t { crime, defense, permitted, lawless };
struct Crime {
    Boundary when;
    std::uint32_t system{};
    combat::Ship actor{}, victim{};
    bool operator==(const Crime &) const = default;
};

// One authority owns the fixed pair. Control comes from the authenticated
// session binding, never the player's command. Only the owner issues bindings.
class Encounter {
  public:
    Encounter() = default;
    Encounter(const Encounter &) = delete;
    Encounter &operator=(const Encounter &) = delete;

    // Owner operations. Rebinding a seat replaces its admission, not its pilot.
    // advance follows the simulation clock; end starts a fresh encounter in place.
    [[nodiscard]] Result<Control> connect(combat::Ship ship);
    [[nodiscard]] Boundary boundary() const { return boundary_; }
    [[nodiscard]] Result<Boundary> advance(Tick tick);
    [[nodiscard]] Result<Boundary> end();
    [[nodiscard]] Result<Boundary> permit(bool enabled);

    // One accepted action per pilot per tick, in owner order. Only the expected
    // boundary and (for crossing) destination are pilot input. Every accepted
    // direct strike prevents its actor from crossing for 60 simulation seconds.
    [[nodiscard]] Result<Verdict> strike(Control control, Boundary expected);
    [[nodiscard]] Result<Boundary> cross(Control control, Boundary expected,
                                         std::uint32_t destination);
    [[nodiscard]] combat::Snapshot health() const { return arena_->snapshot(); }
    // Append-only direct offenses. The borrowed prefix lives with this owner.
    [[nodiscard]] std::span<const Crime> crimes() const { return {cases_.data(), count_}; }

  private:
    struct Pilot {
        combat::Ship ship;
        std::uint32_t system;
        Control control{};
        Tick action{}, aggression{};
    };
    [[nodiscard]] Pilot *lookup(Control control);
    [[nodiscard]] Verdict classify(travel::Security security, combat::Ship actor) const;
    bool permitted_{};
    std::uint64_t admission_{};
    const travel::ConnectedSystems systems_ = travel::streaming_fixture(404);
    Pilot player_{combat::Ship::player, systems_.starter_system};
    Pilot rival_{combat::Ship::rival, systems_.starter_system};
    std::unique_ptr<combat::Arena> arena_ = combat::Arena::create({});
    Boundary boundary_{{1}, 1, 1};
    std::array<Crime, 8> cases_{};
    std::size_t count_{};
};
} // namespace ngen::security
