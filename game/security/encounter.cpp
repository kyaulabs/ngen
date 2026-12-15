#include "security/encounter.hpp"
#include <algorithm>

namespace ngen::security {
using combat::Ship;
namespace {
constexpr auto second = physics::World::ticks_per_second;
constexpr auto arrival = 5 * second;
constexpr auto deadline = 10 * second;
constexpr unsigned penalty = 20;
static_assert((deadline - arrival) / second * penalty >= combat::Health{}.hull);
} // namespace

Result<Control> Encounter::connect(Ship ship) {
    if (ship != Ship::player && ship != Ship::rival)
        return Error::invalid;
    if (admission_ == UINT64_MAX)
        return Error::overflow;
    auto &pilot = ship == Ship::player ? player_ : rival_;
    pilot.control = Control{++admission_};
    return pilot.control;
}

bool Encounter::disconnect(Control control) {
    auto *pilot = lookup(control);
    if (!pilot)
        return false;
    pilot->control = {};
    return true;
}

Encounter::Pilot *Encounter::lookup(Control control) {
    if (!control.admission)
        return nullptr;
    if (player_.control == control)
        return &player_;
    return rival_.control == control ? &rival_ : nullptr;
}

std::optional<Response> Encounter::response(Ship ship) const {
    if (ship == Ship::player)
        return player_.response;
    return ship == Ship::rival ? rival_.response : std::nullopt;
}

std::optional<Error> Encounter::transfer_hold(Ship ship) const {
    if (ship != Ship::player && ship != Ship::rival)
        return Error::invalid;
    const auto status = health();
    if (!(ship == Ship::player ? status.player : status.rival).hull)
        return Error::invalid;
    if (const auto unit = response(ship); unit && !unit->resolved.value)
        return Error::busy;
    return {};
}

void Encounter::enforce(Pilot &pilot, Tick until) {
    if (!pilot.response || pilot.response->resolved.value)
        return;
    auto &unit = *pilot.response;
    const auto elapsed = until.value - unit.dispatched.value;
    if (elapsed < arrival)
        return;
    unit.arrived = {unit.dispatched.value + arrival};
    // Process only the due instants in (previous tick, until], even on a large jump.
    for (auto offset = arrival + second; offset <= deadline && offset <= elapsed;
         offset += second) {
        const Tick due{unit.dispatched.value + offset};
        if (due > boundary_.tick && arena_->apply_hull_damage(pilot.ship, penalty)) {
            unit.resolved = due;
            break;
        }
    }
}

Result<Boundary> Encounter::advance(Tick tick) {
    if (tick <= boundary_.tick)
        return Error::order;
    enforce(player_, tick);
    enforce(rival_, tick);
    boundary_.tick = tick;
    return boundary_;
}

Result<Boundary> Encounter::permit(bool enabled) {
    if (player_.system != rival_.system)
        return Error::invalid;
    if (enabled == permitted_)
        return boundary_;
    if (boundary_.rules == UINT64_MAX)
        return Error::overflow;
    permitted_ = enabled;
    ++boundary_.rules;
    return boundary_;
}

Result<Boundary> Encounter::end() {
    if (boundary_.encounter == UINT64_MAX)
        return Error::overflow;
    ++boundary_.encounter;
    permitted_ = false;
    return boundary_;
}

Result<Boundary> Encounter::cross(Control control, Boundary expected, std::uint32_t destination) {
    auto *pilot = lookup(control);
    if (!pilot || expected != boundary_)
        return Error::stale;
    if (const auto hold = transfer_hold(pilot->ship))
        return *hold;
    const auto route = systems_.gate(pilot->system, destination, true);
    const auto *gate = std::get_if<travel::Route>(&route);
    if (!gate || !gate->route_allowed || !gate->security_allowed)
        return Error::invalid;
    constexpr auto lock_ticks = 60U * second;
    if (pilot->aggression.value && boundary_.tick.value - pilot->aggression.value < lock_ticks)
        return Error::busy;
    if (pilot->action == boundary_.tick)
        return Error::order;
    const auto changed = end();
    if (std::holds_alternative<Boundary>(changed)) {
        pilot->system = destination;
        pilot->action = boundary_.tick;
    }
    return changed;
}

Verdict Encounter::classify(travel::Security security, Ship actor) const {
    if (security == travel::Security::lawless)
        return Verdict::lawless;
    if (permitted_)
        return Verdict::permitted;
    // The two occupants never change identity, including on reconnect.
    const bool defense = std::ranges::any_of(crimes(), [&](const Crime &crime) {
        return crime.when.encounter == boundary_.encounter && crime.victim == actor;
    });
    return defense ? Verdict::defense : Verdict::crime;
}

Result<Verdict> Encounter::strike(Control control, Boundary expected) {
    auto *pilot = lookup(control);
    if (!pilot || expected != boundary_)
        return Error::stale;
    if (player_.system != rival_.system)
        return Error::invalid;
    if (pilot->action == boundary_.tick)
        return Error::order;
    const auto actor = pilot->ship;
    auto &victim = actor == Ship::player ? rival_ : player_;
    const auto site =
        std::ranges::find(systems_.systems, pilot->system, &travel::SystemManifest::id);
    if (site == systems_.systems.end())
        return Error::invalid;
    const auto verdict = classify(site->security, actor);
    if (verdict == Verdict::crime) {
        if (count_ == cases_.size())
            return Error::capacity;
        if (!pilot->response && boundary_.tick.value > UINT64_MAX - deadline)
            return Error::overflow;
    }
    if (std::holds_alternative<combat::Reject>(arena_->fire({actor, victim.ship})))
        return Error::invalid;
    const auto status = health();
    if (victim.response && !(victim.ship == Ship::player ? status.player : status.rival).hull)
        victim.response->resolved = boundary_.tick;
    pilot->action = boundary_.tick;
    pilot->aggression = boundary_.tick;
    if (verdict == Verdict::crime) {
        cases_[count_++] = {boundary_, pilot->system, actor, victim.ship};
        if (!pilot->response)
            pilot->response = Response{boundary_.tick};
    }
    return verdict;
}
} // namespace ngen::security
