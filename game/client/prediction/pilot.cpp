#include "client/prediction/pilot.hpp"
#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace ngen::client {
namespace {
static_assert(pilot::position_limit_metres <= coordinates::local_limit_metres);

Result<std::unique_ptr<flight::Flight>> seed_flight(const pilot::Snapshot &snapshot,
                                                    std::span<const physics::Box> obstacles) {
    if (!snapshot.tick.value || !snapshot.frame_epoch ||
        !pilot::fits_native_position(snapshot.position_metres) ||
        std::holds_alternative<Error>(pilot::encode(snapshot)))
        return Error::invalid;
    // The v1 fixture shares a fixed ship definition and authored obstacle set;
    // wire data describes motion, never collision geometry or actuator limits.
    flight::ShipDefinition ship;
    ship.hull.position_metres = snapshot.position_metres;
    return flight::Flight::create_direct(
        ship, {snapshot.rotation_xyzw, snapshot.velocity_mps, snapshot.angular_velocity_rps},
        obstacles, snapshot.tick);
}

Result<flight::Snapshot> apply(flight::Flight &flight, const pilot::Input &input) {
    const auto written = flight.submit({input.tick, input.sequence, flight.snapshot().entity,
                                        flight::Pilot{input.thrust, input.rotation, input.brake}});
    if (const auto *error = std::get_if<Error>(&written))
        return *error;
    return flight.step();
}
} // namespace

PilotPrediction::PilotPrediction(const pilot::Snapshot &baseline,
                                 std::span<const physics::Box> obstacles,
                                 std::unique_ptr<flight::Flight> flight)
    : baseline_(baseline), flight_(std::move(flight)), obstacle_count_(obstacles.size()),
      sequence_(baseline.applied_sequence) {
    std::ranges::copy(obstacles, obstacles_.begin());
}

Result<std::unique_ptr<PilotPrediction>>
PilotPrediction::open(const pilot::Snapshot &snapshot,
                      std::span<const physics::Box> obstacles) try {
    auto forked = seed_flight(snapshot, obstacles);
    if (const auto *error = std::get_if<Error>(&forked))
        return *error;
    return std::unique_ptr<PilotPrediction>(new PilotPrediction(
        snapshot, obstacles, std::get<std::unique_ptr<flight::Flight>>(std::move(forked))));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<pilot::Input> PilotPrediction::predict(flight::Pilot intent) {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    if (pending_count_ == capacity)
        return Error::capacity;
    const auto tick = next(flight_->snapshot().tick);
    if (const auto *error = std::get_if<Error>(&tick))
        return *error;
    if (sequence_ == UINT64_MAX)
        return Error::overflow;
    const pilot::Input input{baseline_.lease, std::get<Tick>(tick), sequence_ + 1,
                             intent.thrust,   intent.rotation,      intent.brake};
    const auto advanced = apply(*flight_, input);
    if (const auto *error = std::get_if<Error>(&advanced))
        return *error;
    sequence_ = input.sequence;
    pending_[pending_count_++] = input;
    return input;
}

Result<Correction> PilotPrediction::reconcile(const pilot::Snapshot &snapshot) try {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    if (snapshot.lease != baseline_.lease || snapshot.frame != baseline_.frame ||
        snapshot.frame_epoch != baseline_.frame_epoch || snapshot.tick <= baseline_.tick ||
        snapshot.applied_sequence < baseline_.applied_sequence)
        return Error::stale;
    if (snapshot.applied_sequence > sequence_)
        return Error::invalid;
    const auto ready = std::span{pending_}.first(pending_count_);
    const auto future =
        std::ranges::find_if(ready, [&](const auto &input) { return input.tick > snapshot.tick; });
    if (future != ready.end() && future->sequence <= snapshot.applied_sequence)
        return Error::invalid;
    auto forked = seed_flight(snapshot, std::span{obstacles_}.first(obstacle_count_));
    if (const auto *error = std::get_if<Error>(&forked))
        return *error;
    auto replacement = std::get<std::unique_ptr<flight::Flight>>(std::move(forked));
    for (auto it = future; it != ready.end(); ++it) {
        const auto replay = apply(*replacement, *it);
        if (const auto *error = std::get_if<Error>(&replay))
            return *error;
    }
    const auto before = flight_->snapshot();
    const auto after = replacement->snapshot();
    Correction report{.replayed = static_cast<std::size_t>(ready.end() - future),
                      .retired = static_cast<std::size_t>(future - ready.begin()),
                      .metres = {}};
    if (before.tick == after.tick) {
        const auto &a = before.body.position_metres;
        const auto &b = after.body.position_metres;
        report.metres = std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
    }
    if (report.retired)
        std::copy(future, ready.end(), pending_.begin());
    pending_count_ = report.replayed;
    baseline_ = snapshot;
    flight_ = std::move(replacement);
    return report;
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

pilot::Snapshot PilotPrediction::predicted() const {
    const auto native = flight_->snapshot();
    auto view = baseline_;
    view.tick = native.tick;
    view.position_metres = native.body.position_metres;
    view.rotation_xyzw = native.body.rotation_xyzw;
    view.velocity_mps = native.body.velocity_mps;
    view.angular_velocity_rps = native.body.angular_velocity_rps;
    return view;
}
} // namespace ngen::client
