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

bool valid(Action action) {
    if (action.source == Source::direct || action.source == Source::tractor)
        return action.spread == Spread::none;
    return (action.source == Source::drone || action.source == Source::projectile) &&
           (action.spread == Spread::none || action.spread == Spread::splash ||
            action.spread == Spread::chain);
}
unsigned delay(Action action) {
    if (action.source == Source::tractor || action.source == Source::direct)
        return 0;
    return action.spread == Spread::chain ? 2U : 1U;
}
} // namespace

Result<Control> Encounter::connect(Ship ship) {
    auto *pilot = seat(ship);
    if (!pilot)
        return Error::invalid;
    if (admission_ == UINT64_MAX)
        return Error::overflow;
    pilot->control = Control{++admission_};
    return pilot->control;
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
    const auto it = std::ranges::find(pilots_, control, &Pilot::control);
    return it == pilots_.end() ? nullptr : &*it;
}

Encounter::Pilot *Encounter::seat(Ship ship) {
    const auto it = std::ranges::find(pilots_, ship, &Pilot::ship);
    return it == pilots_.end() ? nullptr : &*it;
}

bool Encounter::alive(Ship ship) const {
    const auto status = health();
    if (ship == Ship::player)
        return status.player.hull != 0;
    if (ship == Ship::rival)
        return status.rival.hull != 0;
    return ship == Ship::bystander && status.bystander.hull != 0;
}

std::optional<Response> Encounter::response(Ship ship) const {
    const auto it = std::ranges::find(pilots_, ship, &Pilot::ship);
    return it == pilots_.end() ? std::nullopt : it->response;
}

std::optional<Error> Encounter::transfer_hold(Ship ship) const {
    if (!alive(ship))
        return Error::invalid;
    if (const auto unit = response(ship); unit && !unit->resolved.value)
        return Error::busy;
    if (std::ranges::any_of(
            traces(), [ship](const Trace &trace) { return trace.actor == ship && trace.reserved; }))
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
    // Each admitted action has at most two future stages. Visit them in order
    // before jumping the rest of the way, even across a police deadline.
    for (unsigned i = 0; used_ && i < 2 && tick.value - boundary_.tick.value > 1; ++i)
        step_to({boundary_.tick.value + 1});
    step_to(tick);
    return boundary_;
}

void Encounter::step_to(Tick tick) {
    for (auto &pilot : pilots_)
        enforce(pilot, tick);
    boundary_.tick = tick;
    for (std::size_t i = 0; i < used_; ++i) {
        auto &trace = history_[i];
        const auto age = tick.value - trace.when.tick.value;
        const auto last = delay(trace.action);
        if (age > last)
            continue;
        if (age == 1)
            trace.primary = harm(trace, trace.action.target);
        if (age != last)
            continue;
        if (trace.collateral_verdict && trace.primary.value) {
            trace.secondary = harm(trace, trace.collateral);
            if (trace.secondary.value && trace.reserved)
                record(*seat(trace.actor), trace.collateral, i + 1);
        }
        trace.reserved = false;
    }
}

Tick Encounter::harm(const Trace &trace, Ship target) {
    auto &victim = *seat(target);
    if (victim.entered > trace.when.encounter || !alive(target))
        return {};
    if (arena_->apply_hull_damage(target, 20) && victim.response)
        victim.response->resolved = boundary_.tick;
    seat(trace.actor)->aggression = boundary_.tick;
    return boundary_.tick;
}

Result<Boundary> Encounter::permit(bool enabled) {
    if (pilots_[0].system != pilots_[1].system)
        return Error::invalid;
    if (enabled == permitted_)
        return boundary_;
    if (boundary_.rules == UINT64_MAX)
        return Error::overflow;
    permitted_ = enabled;
    ++boundary_.rules;
    return boundary_;
}

Result<Boundary> Encounter::assign_drone(Ship owner) {
    if (!alive(owner) || seat(owner)->system != seat(drone_owner_)->system)
        return Error::invalid;
    if (owner == drone_owner_)
        return boundary_;
    if (boundary_.rules == UINT64_MAX)
        return Error::overflow;
    drone_owner_ = owner;
    ++boundary_.rules;
    return boundary_;
}

Result<Boundary> Encounter::end() {
    if (boundary_.encounter == UINT64_MAX)
        return Error::overflow;
    defense_since_ = ++boundary_.encounter;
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
    if (boundary_.encounter == UINT64_MAX)
        return Error::overflow;
    pilot->entered = ++boundary_.encounter;
    pilot->system = destination;
    pilot->action = boundary_.tick;
    if (pilot->ship != Ship::bystander)
        permitted_ = false;
    return boundary_;
}

Verdict Encounter::classify(travel::Security security, const Pilot &actor,
                            const Pilot &victim) const {
    if (security == travel::Security::lawless)
        return Verdict::lawless;
    if (permitted_ && actor.ship != Ship::bystander && victim.ship != Ship::bystander)
        return Verdict::permitted;
    const auto since = std::max({defense_since_, actor.entered, victim.entered});
    const bool defense = std::ranges::any_of(crimes(), [&](const Crime &crime) {
        return crime.when.encounter >= since && crime.victim == actor.ship &&
               crime.actor == victim.ship;
    });
    return defense ? Verdict::defense : Verdict::crime;
}

Result<Verdict> Encounter::strike(Control control, Boundary expected) {
    auto *pilot = lookup(control);
    if (!pilot || expected != boundary_)
        return Error::stale;
    if (pilot->ship == Ship::bystander)
        return Error::invalid;
    return admit(*pilot,
                 {Source::direct, pilot->ship == Ship::player ? Ship::rival : Ship::player});
}

Result<Verdict> Encounter::act(Control control, Boundary expected, Action action) {
    auto *actor = lookup(control);
    if (!actor || expected != boundary_)
        return Error::stale;
    return admit(*actor, action);
}

void Encounter::record(Pilot &actor, Ship victim, std::size_t cause) {
    cases_[count_++] = {boundary_, actor.system, actor.ship, victim, cause};
    if (!actor.response) {
        actor.response = Response{boundary_.tick};
        if (!alive(actor.ship))
            actor.response->resolved = boundary_.tick;
    }
}

Result<Verdict> Encounter::admit(Pilot &actor, Action action) {
    auto *victim = seat(action.target);
    if (!victim || victim == &actor || actor.system != victim->system || !alive(actor.ship) ||
        !alive(victim->ship))
        return Error::invalid;
    if (actor.action == boundary_.tick)
        return Error::order;
    const bool direct = action.source == Source::direct;
    if (!valid(action) || (action.source == Source::drone && actor.ship != drone_owner_))
        return Error::invalid;
    const auto site =
        std::ranges::find(systems_.systems, actor.system, &travel::SystemManifest::id);
    if (site == systems_.systems.end())
        return Error::invalid;
    const auto verdict = classify(site->security, actor, *victim);
    Trace trace{boundary_, actor.system, actor.ship, action, verdict};
    if (action.spread != Spread::none) {
        for (const auto &other : pilots_) {
            if (&other != &actor && &other != victim && other.system == actor.system &&
                alive(other.ship)) {
                trace.collateral = other.ship;
                trace.collateral_verdict = classify(site->security, actor, other);
                trace.reserved = trace.collateral_verdict == Verdict::crime;
            }
        }
    }
    // Never let a later command take an in-flight effect's case slot. The
    // primary offense dispatches now, a collateral-only offense on actual harm.
    const auto reserved =
        static_cast<std::size_t>(std::ranges::count(traces(), true, &Trace::reserved));
    const auto needed = (verdict == Verdict::crime ? 1U : 0U) + (trace.reserved ? 1U : 0U);
    if (count_ + reserved + needed > cases_.size())
        return Error::capacity;
    const auto last = delay(action);
    if (!actor.response && needed != 0 &&
        boundary_.tick.value > UINT64_MAX - deadline - (verdict == Verdict::crime ? 0U : last))
        return Error::overflow;
    if (direct) {
        if (actor.ship == Ship::bystander || victim->ship == Ship::bystander) {
            // Owner-resolved third seat is outside the arena's two-body trace.
            (void)harm(trace, victim->ship);
        } else {
            if (std::holds_alternative<combat::Reject>(arena_->fire({actor.ship, victim->ship})))
                return Error::invalid;
            if (victim->response && !alive(victim->ship))
                victim->response->resolved = boundary_.tick;
        }
    } else {
        if (used_ == history_.size())
            return Error::capacity;
        if (boundary_.tick.value > UINT64_MAX - last)
            return Error::overflow;
        history_[used_++] = trace;
    }
    actor.action = actor.aggression = boundary_.tick;
    if (verdict == Verdict::crime)
        record(actor, victim->ship, direct ? 0 : used_);
    return verdict;
}
} // namespace ngen::security
