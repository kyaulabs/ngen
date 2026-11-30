#include "navigation/session.hpp"
#include "travel/journey.hpp"
#include <algorithm>
#include <exception>
#include <new>
#include <utility>

namespace ngen::navigation {
namespace {
static_assert(Session::obstacle_capacity + 1 == physics::World::body_capacity);
static_assert(Session::ticks_per_second == physics::World::ticks_per_second);
using NativeBoxes = std::array<physics::Box, Session::obstacle_capacity>;

std::span<const physics::Box> translate_boxes(NativeBoxes &storage,
                                              std::span<const StaticBox> boxes) {
    std::ranges::transform(boxes, storage.begin(), [](const StaticBox &box) {
        return physics::Box{box.half_extent_metres, box.position_metres, 1000, false};
    });
    return std::span{storage}.first(boxes.size());
}

travel::Route native_route(const Route &route) {
    return {
        route.source, route.destination, route.duration_ticks, route.collision_revision, true, true,
        true};
}

travel::Command envelope(const travel::Journey &journey, Command command) {
    return {journey.snapshot().vessel, command.tick, command.sequence};
}

Phase public_phase(travel::Phase phase) {
    switch (phase) {
    case travel::Phase::local:
        return Phase::local;
    case travel::Phase::entry:
        return Phase::entry;
    case travel::Phase::transit:
        return Phase::transit;
    case travel::Phase::exit:
        return Phase::exit;
    case travel::Phase::arrived:
        return Phase::arrived;
    }
    std::terminate();
}

Snapshot public_snapshot(const travel::Snapshot &state) {
    Snapshot value{state.tick, public_phase(state.phase), state.trip, state.route_position, {}};
    if (const auto &local = state.local) {
        const auto &body = local->body;
        value.local =
            LocalState{local->frame,
                       body.position_metres,
                       body.rotation_xyzw,
                       body.velocity_mps,
                       body.angular_velocity_rps,
                       local->mode == flight::Mode::direct ? Mode::direct : Mode::tactical};
    }
    return value;
}

Result<Snapshot> public_snapshot(const Result<travel::Snapshot> &outcome) {
    if (const auto *error = std::get_if<Error>(&outcome))
        return *error;
    return public_snapshot(std::get<travel::Snapshot>(outcome));
}
} // namespace

Session::Session(std::unique_ptr<travel::Journey> journey) : journey_(std::move(journey)) {}
Session::~Session() = default;

Result<std::unique_ptr<Session>> Session::create(const Route &initial_route,
                                                 const VesselDefinition &vessel,
                                                 std::span<const StaticBox> obstacles,
                                                 Tick initial_tick) {
    if (obstacles.size() > obstacle_capacity)
        return Error::capacity;
    NativeBoxes storage;
    flight::ShipDefinition ship;
    ship.hull.half_extent_metres = vessel.half_extent_metres;
    ship.hull.mass_kg = vessel.mass_kg;
    ship.maximum_force_newtons = vessel.maximum_force_newtons;
    ship.maximum_torque_newton_metres = vessel.maximum_torque_newton_metres;
    ship.maximum_speed_mps = vessel.maximum_speed_mps;
    ship.maximum_angular_speed_rps = vessel.maximum_angular_speed_rps;
    auto created = travel::Journey::create(native_route(initial_route), ship,
                                           translate_boxes(storage, obstacles), initial_tick);
    if (const auto *error = std::get_if<Error>(&created))
        return *error;
    try {
        return std::unique_ptr<Session>(
            new Session(std::get<std::unique_ptr<travel::Journey>>(std::move(created))));
    } catch (const std::bad_alloc &) {
        return Error::capacity;
    }
}

Snapshot Session::snapshot() const { return public_snapshot(journey_->snapshot()); }

Result<std::monostate> Session::submit(Command command, const Intent &intent) {
    flight::Intent native;
    if (const auto *mode = std::get_if<SetMode>(&intent)) {
        if (mode->mode != Mode::direct && mode->mode != Mode::tactical)
            return Error::invalid;
        native = flight::SetMode{mode->mode == Mode::direct ? flight::Mode::direct
                                                            : flight::Mode::tactical};
    } else if (const auto *pilot = std::get_if<Pilot>(&intent)) {
        native = flight::Pilot{pilot->thrust, pilot->rotation, pilot->brake};
    } else {
        native = flight::Destination{std::get<Destination>(intent).position_metres};
    }
    return journey_->submit({command.tick, command.sequence, journey_->snapshot().vessel, native});
}

Result<Snapshot> Session::begin_from_berth(Command command, const Route &route) {
    return public_snapshot(
        journey_->begin_from_berth(envelope(*journey_, command), native_route(route)));
}

Result<Snapshot> Session::cancel(Command command, std::uint64_t trip) {
    return public_snapshot(journey_->cancel(envelope(*journey_, command), trip));
}

Result<Snapshot> Session::step() { return public_snapshot(journey_->step()); }

Result<Snapshot> Session::arrive(Command command, std::uint64_t trip, const CollisionSite *site) {
    const auto request = envelope(*journey_, command);
    if (!site)
        return public_snapshot(journey_->arrive(request, trip, nullptr));
    if (site->obstacles.size() > obstacle_capacity)
        return Error::capacity;
    NativeBoxes storage;
    const travel::CollisionSite profile{site->origin, site->revision,
                                        translate_boxes(storage, site->obstacles)};
    return public_snapshot(journey_->arrive(request, trip, &profile));
}
} // namespace ngen::navigation
