#include "security/encounter.hpp"
#include <algorithm>

namespace ngen::security {
using combat::Ship;

Result<Control> Encounter::connect(Ship ship) {
    if (ship != Ship::player && ship != Ship::rival)
        return Error::invalid;
    if (admission_ == UINT64_MAX)
        return Error::overflow;
    auto &pilot = ship == Ship::player ? player_ : rival_;
    pilot.control = Control{++admission_};
    return pilot.control;
}

Encounter::Pilot *Encounter::lookup(Control control) {
    if (!control.admission)
        return nullptr;
    if (player_.control == control)
        return &player_;
    return rival_.control == control ? &rival_ : nullptr;
}

Result<Boundary> Encounter::advance(Tick tick) {
    if (tick <= boundary_.tick)
        return Error::order;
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
    const auto status = health();
    const auto &vessel = pilot->ship == Ship::player ? status.player : status.rival;
    if (!vessel.hull)
        return Error::invalid;
    const auto route = systems_.gate(pilot->system, destination, true);
    const auto *gate = std::get_if<travel::Route>(&route);
    if (!gate || !gate->route_allowed || !gate->security_allowed)
        return Error::invalid;
    constexpr auto lock_ticks = 60U * physics::World::ticks_per_second;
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
    const auto victim = actor == Ship::player ? Ship::rival : Ship::player;
    const auto site =
        std::ranges::find(systems_.systems, pilot->system, &travel::SystemManifest::id);
    if (site == systems_.systems.end())
        return Error::invalid;
    const auto verdict = classify(site->security, actor);
    if (verdict == Verdict::crime && count_ == cases_.size())
        return Error::capacity;
    if (std::holds_alternative<combat::Reject>(arena_->fire({actor, victim})))
        return Error::invalid;
    pilot->action = boundary_.tick;
    pilot->aggression = boundary_.tick;
    if (verdict == Verdict::crime)
        cases_[count_++] = {boundary_, pilot->system, actor, victim};
    return verdict;
}
} // namespace ngen::security
