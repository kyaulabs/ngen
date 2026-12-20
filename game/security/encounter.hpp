#pragma once
#include "combat/arena.hpp"
#include "travel/system_manifest.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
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
// One NPC response per fixed ship. Zero means the event has not happened.
// The ship may be lost (and the response resolved) even before arrival.
struct Response {
    Tick dispatched{}, arrived{}, resolved{};
    bool operator==(const Response &) const = default;
};
enum class Source : std::uint8_t { direct, drone, projectile, tractor };
enum class Spread : std::uint8_t { none, splash, chain };
struct Action {
    Source source{};
    combat::Ship target{};
    Spread spread{};
};
struct Trace {
    Boundary when;
    std::uint32_t system{};
    combat::Ship actor{};
    Action action{};
    Verdict verdict{};
    Tick primary{}; // Tick of actual harm; zero for no harm.
    combat::Ship collateral{};
    std::optional<Verdict> collateral_verdict{};
    Tick secondary{};
    bool reserved{}; // Holds a case slot until the possible collateral harm resolves.
};
struct Crime {
    Boundary when;
    std::uint32_t system{};
    combat::Ship actor{}, victim{};
    std::size_t cause{}; // One-based trace number; zero for a direct strike.
    bool operator==(const Crime &) const = default;
};

// One authority owns three fixed seats. Control comes from the authenticated
// session binding, never the player's command. Only the owner issues bindings.
class Encounter {
  public:
    Encounter() = default;
    Encounter(const Encounter &) = delete;
    Encounter &operator=(const Encounter &) = delete;

    // Owner operations. Rebinding a seat replaces its admission, not its pilot.
    // At each due tick, police precede indirect effects, then new input.
    // Disconnect and end cancel neither admitted work nor dispatched responses.
    [[nodiscard]] Result<Control> connect(combat::Ship ship);
    [[nodiscard]] bool disconnect(Control control);
    [[nodiscard]] Boundary boundary() const { return boundary_; }
    [[nodiscard]] Result<Boundary> advance(Tick tick);
    [[nodiscard]] Result<Boundary> end();
    [[nodiscard]] Result<Boundary> permit(bool enabled);
    // Owner-only handoff of the fixture drone, not a ship title transfer.
    [[nodiscard]] Result<Boundary> assign_drone(combat::Ship owner);

    // One accepted action per pilot per tick. strike addresses the original
    // pair; act takes a host-validated action, never a caller-supplied actor,
    // damage amount or collateral list. An action and each actual harm restart
    // the actor's 60-second travel restriction.
    [[nodiscard]] Result<Verdict> strike(Control control, Boundary expected);
    [[nodiscard]] Result<Verdict> act(Control control, Boundary expected, Action action);
    [[nodiscard]] Result<Boundary> cross(Control control, Boundary expected,
                                         std::uint32_t destination);
    [[nodiscard]] std::optional<Response> response(combat::Ship ship) const;
    // Recheck before a title change. No hold is not proof of ownership.
    [[nodiscard]] std::optional<Error> transfer_hold(combat::Ship ship) const;
    [[nodiscard]] bool alive(combat::Ship ship) const;
    [[nodiscard]] combat::Snapshot health() const { return arena_->snapshot(); }
    // Both borrowed prefixes live with this owner. Cases are append-only;
    // trace outcomes and reservations change as scheduled effects resolve.
    [[nodiscard]] std::span<const Trace> traces() const { return {history_.data(), used_}; }
    [[nodiscard]] std::span<const Crime> crimes() const { return {cases_.data(), count_}; }

  private:
    struct Pilot {
        combat::Ship ship;
        std::uint32_t system;
        Control control{};
        Tick action{}, aggression{};
        std::optional<Response> response{};
        std::uint64_t entered{1};
    };
    [[nodiscard]] Pilot *lookup(Control control);
    [[nodiscard]] Pilot *seat(combat::Ship ship);
    void enforce(Pilot &pilot, Tick until);
    void step_to(Tick tick);
    [[nodiscard]] Tick harm(const Trace &trace, combat::Ship victim);
    void record(Pilot &actor, combat::Ship victim, std::size_t cause);
    [[nodiscard]] Result<Verdict> admit(Pilot &actor, Action action);
    [[nodiscard]] Verdict classify(travel::Security security, const Pilot &actor,
                                   const Pilot &victim) const;
    std::uint64_t defense_since_{1};
    bool permitted_{};
    combat::Ship drone_owner_{combat::Ship::player};
    std::uint64_t admission_{};
    const travel::ConnectedSystems systems_ = travel::streaming_fixture(404);
    std::array<Pilot, 3> pilots_{Pilot{combat::Ship::player, systems_.starter_system},
                                 Pilot{combat::Ship::rival, systems_.starter_system},
                                 Pilot{combat::Ship::bystander, systems_.starter_system}};
    std::unique_ptr<combat::Arena> arena_ = combat::Arena::create({});
    Boundary boundary_{{1}, 1, 1};
    std::array<Trace, 8> history_{};
    std::size_t used_{};
    std::array<Crime, 8> cases_{};
    std::size_t count_{};
};
} // namespace ngen::security
