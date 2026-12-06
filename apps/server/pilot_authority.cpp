#include "pilot_authority.hpp"
#include <algorithm>
#include <new>
#include <utility>

namespace ngen::server {
PilotAuthority::PilotAuthority(Seat seat, AuthorityInstance instance,
                               std::unique_ptr<flight::Flight> flight, InputWindow window)
    : seat_(seat), instance_(instance), flight_(std::move(flight)), window_(window) {}

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::create(Seat seat, AuthorityInstance instance,
                       std::span<const physics::Box> obstacles, InputWindow window) try {
    if (!seat.identity || !seat.vessel || !instance.value || !window.ticks ||
        window.ticks > InputWindow::capacity)
        return Error::invalid;
    auto opened = flight::Flight::create({}, obstacles);
    if (const auto *error = std::get_if<Error>(&opened))
        return *error;
    auto flight = std::get<std::unique_ptr<flight::Flight>>(std::move(opened));
    const auto direct = flight->submit(
        {Tick{1}, 1, flight->snapshot().entity, flight::SetMode{flight::Mode::direct}});
    if (const auto *error = std::get_if<Error>(&direct))
        return *error;
    const auto ready = flight->step();
    if (const auto *error = std::get_if<Error>(&ready))
        return *error;
    return std::unique_ptr<PilotAuthority>(
        new PilotAuthority(seat, instance, std::move(flight), window));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<pilot::Snapshot> PilotAuthority::grant(net::Peer peer) {
    if (closed_)
        return Error::closed;
    if (peer.identity != seat_.identity || !peer.admission)
        return Error::invalid;
    if (peer_.admission)
        return peer_ == peer ? Result<pilot::Snapshot>{publish()}
                             : Result<pilot::Snapshot>{Error::busy};
    if (peer.admission <= lease_version_)
        return Error::stale;
    lease_version_ = peer.admission;
    peer_ = peer;
    applied_ = 0;
    return publish();
}

void PilotAuthority::revoke(net::Peer peer) {
    if (peer_.admission && peer == peer_) {
        pending_ = {};
        peer_ = {};
    }
}

std::optional<pilot::Receipt> PilotAuthority::submit(net::Peer peer,
                                                     std::span<const unsigned char> frame) {
    const auto tick = flight_->snapshot().tick;
    const auto decoded = pilot::decode_input(frame);
    const auto *input = std::get_if<pilot::Input>(&decoded);
    if (!input)
        return pilot::Receipt{tick, 0, pilot::Verdict::malformed};
    const auto refuse = [&](pilot::Verdict why) {
        return pilot::Receipt{tick, input->sequence, why};
    };
    if (closed_ || !peer_.admission || peer != peer_ ||
        input->lease != pilot::Lease{instance_.value, lease_version_, seat_.vessel})
        return refuse(pilot::Verdict::denied);
    const auto slots = std::span{pending_}.first(window_.ticks);
    if (input->sequence <= applied_ || std::ranges::any_of(slots, [&](const auto &queued) {
            return queued && queued->sequence == input->sequence;
        }))
        return refuse(pilot::Verdict::replay);
    if (input->tick <= tick || input->tick.value - tick.value > window_.ticks)
        return refuse(pilot::Verdict::wrong_tick);
    auto &pending = slots[input->tick.value % window_.ticks];
    if (pending)
        return refuse(pilot::Verdict::busy);
    // Out-of-order arrival is fine; sequence order must still match tick order.
    if (std::ranges::any_of(slots, [&](const auto &queued) {
            return queued && ((input->tick < queued->tick) != (input->sequence < queued->sequence));
        }))
        return refuse(pilot::Verdict::replay);
    pending = *input;
    return {};
}

Result<PilotTick> PilotAuthority::step() {
    if (closed_)
        return Error::closed;
    const auto prior = flight_->snapshot();
    const auto next_tick = next(prior.tick);
    if (const auto *error = std::get_if<Error>(&next_tick))
        return *error;
    const auto tick = std::get<Tick>(next_tick);
    // Controls are leased for one tick. Without a fresh input, coast instead
    // of inheriting thrust from a disconnected or previous controller.
    auto &pending = pending_.at(tick.value % window_.ticks);
    const auto intent = pending ? flight::Pilot{pending->thrust, pending->rotation, pending->brake}
                                : flight::Pilot{};
    const auto submitted = flight_->submit({tick, tick.value, prior.entity, intent});
    if (const auto *error = std::get_if<Error>(&submitted)) {
        closed_ = true;
        return *error;
    }
    const auto stepped = flight_->step();
    if (const auto *error = std::get_if<Error>(&stepped)) {
        closed_ = true;
        return *error;
    }
    const auto &state = std::get<flight::Snapshot>(stepped);
    if (!pilot::fits_native_position(state.body.position_metres)) {
        // The native update cannot be rolled back. Close before acknowledging or
        // publishing the out-of-domain pose, even when the ship has no lease.
        closed_ = true;
        return Error::overflow;
    }
    std::optional<pilot::Receipt> receipt;
    if (pending) {
        applied_ = pending->sequence;
        receipt = pilot::Receipt{tick, applied_, pilot::Verdict::applied};
        pending.reset();
    }
    return PilotTick{snapshot(), receipt};
}

std::optional<pilot::Snapshot> PilotAuthority::snapshot() const {
    if (!peer_.admission || closed_)
        return {};
    return publish();
}

pilot::Snapshot PilotAuthority::publish() const {
    const auto local = flight_->snapshot();
    return pilot::Snapshot{{instance_.value, lease_version_, seat_.vessel},
                           local.tick,
                           applied_,
                           local.frame.stamp.id,
                           local.frame.stamp.epoch,
                           local.body.position_metres,
                           local.body.rotation_xyzw,
                           local.body.velocity_mps,
                           local.body.angular_velocity_rps};
}
} // namespace ngen::server
