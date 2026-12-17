#include "server/fighter_authority.hpp"
#include <new>
#include <utility>

namespace ngen::server {
namespace {
constexpr double link_metres = 1000, recovery_metres = 50;
constexpr physics::Box carrier_hull{{24, 8, 8}, {}, 160000};
} // namespace

FighterAuthority::FighterAuthority(Seat seat, AuthorityInstance instance, std::uint64_t fighter,
                                   std::unique_ptr<physics::World> world, physics::BodyId body)
    : seat_(seat), instance_(instance), fighter_(fighter), world_(std::move(world)),
      carrier_body_(body) {}

Result<std::unique_ptr<FighterAuthority>>
FighterAuthority::create(Seat carrier, AuthorityInstance instance, std::uint64_t fighter) try {
    if (!carrier.identity || !carrier.vessel || !instance.value || !fighter ||
        carrier.vessel == fighter)
        return Error::invalid;
    auto opened = physics::World::create({}, {}, physics::World::Contact::buffered, 2);
    if (const auto *error = std::get_if<Error>(&opened))
        return *error;
    auto world = std::get<std::unique_ptr<physics::World>>(std::move(opened));
    const auto body = world->add_box(carrier_hull);
    if (const auto *error = std::get_if<Error>(&body))
        return *error;
    return std::unique_ptr<FighterAuthority>(new FighterAuthority(
        carrier, instance, fighter, std::move(world), std::get<physics::BodyId>(body)));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

std::optional<Error> FighterAuthority::unavailable() const {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    return {};
}

// Only reached on the owner thread with an open world and a live private ID.
physics::BodyState FighterAuthority::live(physics::BodyId id) const {
    return std::get<physics::BodyState>(world_->state(id));
}

std::optional<flight::Snapshot> FighterAuthority::state(std::uint64_t vessel) const {
    if (unavailable())
        return {};
    const auto id = vessel == seat_.vessel ? carrier_body_ : fighter_body_;
    if (!id.world || (vessel != seat_.vessel && vessel != fighter_))
        return {};
    const auto body = live(id);
    return flight::Snapshot{.entity = {id.slot, id.generation},
                            .tick = body.tick,
                            .mode = flight::Mode::direct,
                            .body = body,
                            .flight_camera = {},
                            .navigation = {},
                            .frame = std::get<coordinates::Frame>(world_->frame())};
}

pilot::Snapshot FighterAuthority::publish() const {
    const auto body = live(lease_.vessel == fighter_ ? fighter_body_ : carrier_body_);
    return {lease_,
            body.tick,
            applied_,
            body.frame.id,
            body.frame.epoch,
            body.position_metres,
            body.rotation_xyzw,
            body.velocity_mps,
            body.angular_velocity_rps};
}

Result<pilot::Snapshot> FighterAuthority::grant(net::Peer peer) {
    if (const auto error = unavailable())
        return *error;
    if (!carrier_body_.world)
        return Error::closed;
    if (peer.identity != seat_.identity || !peer.admission)
        return Error::invalid;
    if (peer_.admission)
        return peer_ == peer ? Result<pilot::Snapshot>{publish()} : Error::busy;
    if (peer.admission <= last_admission_)
        return Error::stale;
    if (lease_.version == UINT64_MAX)
        return Error::overflow;
    last_admission_ = peer.admission;
    peer_ = peer;
    transfer(seat_.vessel);
    return publish();
}

void FighterAuthority::transfer(std::uint64_t vessel) {
    pending_.reset();
    applied_ = 0;
    lease_ = {instance_.value, lease_.version + 1, vessel};
}

void FighterAuthority::revoke(net::Peer peer) {
    if (!unavailable() && peer_ == peer) {
        peer_ = {};
        pending_.reset();
        applied_ = 0;
    }
}

Result<std::monostate> FighterAuthority::destroy(physics::BodyId body) {
    if (const auto error = unavailable())
        return *error;
    if (!body.world || (body != fighter_body_ && body != carrier_body_))
        return Error::stale;
    const auto retired = world_->retire(body);
    if (const auto *error = std::get_if<Error>(&retired))
        return *error;
    if (body == carrier_body_) {
        carrier_body_ = {};
        revoke(peer_);
        return std::monostate{};
    }
    fighter_body_ = {};
    fighter_lost_ = true;
    if (peer_.admission) {
        if (lease_.version == UINT64_MAX)
            revoke(peer_);
        else
            transfer(seat_.vessel);
    }
    return std::monostate{};
}

bool FighterAuthority::within(double metres) const {
    const auto a = live(carrier_body_).position_metres;
    const auto b = live(fighter_body_).position_metres;
    double squared{};
    for (std::size_t axis = 0; axis < a.size(); ++axis) {
        const auto delta = a[axis] - b[axis];
        squared += delta * delta;
    }
    return squared <= metres * metres;
}

Result<pilot::Snapshot> FighterAuthority::request(net::Peer peer, pilot::Lease expected,
                                                  Action action) {
    if (const auto error = unavailable())
        return *error;
    if (!peer_.admission || peer != peer_ || expected != lease_)
        return Error::stale;
    if (lease_.version == UINT64_MAX)
        return Error::overflow;
    auto vessel = seat_.vessel;
    if (action == Action::deploy) {
        if (fighter_lost_)
            return Error::closed;
        if (fighter_body_.world)
            return Error::busy;
        auto hull = flight::ShipDefinition{}.hull;
        hull.position_metres = live(carrier_body_).position_metres;
        hull.position_metres[0] += 32;
        const auto launched = world_->add_clear_box(hull);
        if (const auto *error = std::get_if<Error>(&launched))
            return *error;
        fighter_body_ = std::get<physics::BodyId>(launched);
    } else if (action == Action::recall && fighter_body_.world) {
        if (!within(recovery_metres))
            return Error::busy;
        const auto retired = world_->retire(fighter_body_);
        if (const auto *error = std::get_if<Error>(&retired))
            return *error;
        fighter_body_ = {};
    } else if (action == Action::fighter && fighter_body_.world && lease_.vessel == seat_.vessel) {
        if (!within(link_metres))
            return Error::busy;
        vessel = fighter_;
    } else if (action != Action::carrier || lease_.vessel != fighter_) {
        return Error::invalid;
    }
    transfer(vessel);
    return publish();
}

std::optional<pilot::Receipt> FighterAuthority::submit(net::Peer peer,
                                                       std::span<const unsigned char> frame) {
    if (unavailable())
        return pilot::Receipt{{}, 0, pilot::Verdict::denied};
    const auto tick = std::get<coordinates::Frame>(world_->frame()).stamp.tick;
    const auto decoded = pilot::decode_input(frame);
    const auto *input = std::get_if<pilot::Input>(&decoded);
    if (!input)
        return pilot::Receipt{tick, 0, pilot::Verdict::malformed};
    if (!peer_.admission || peer_ != peer || input->lease != lease_)
        return pilot::Receipt{tick, input->sequence, pilot::Verdict::denied};
    if (input->sequence <= applied_ || (pending_ && input->sequence == pending_->sequence))
        return pilot::Receipt{tick, input->sequence, pilot::Verdict::replay};
    if (input->tick <= tick || input->tick.value - tick.value != 1)
        return pilot::Receipt{tick, input->sequence, pilot::Verdict::wrong_tick};
    if (pending_)
        return pilot::Receipt{tick, input->sequence, pilot::Verdict::busy};
    pending_ = *input;
    return {};
}

Result<FighterTick> FighterAuthority::step() {
    if (const auto error = unavailable())
        return *error;
    if (pending_) {
        flight::ShipDefinition ship;
        const bool home = lease_.vessel == seat_.vessel;
        if (home) {
            ship.hull = carrier_hull;
            ship.maximum_force_newtons.fill(960000);
            ship.maximum_torque_newton_metres.fill(20000000.F);
        }
        const auto driven =
            flight::apply_direct(*world_, home ? carrier_body_ : fighter_body_, ship,
                                 {pending_->thrust, pending_->rotation, pending_->brake});
        if (const auto *error = std::get_if<Error>(&driven)) {
            closed_ = true;
            return *error;
        }
    }
    const auto advanced = world_->step();
    if (const auto *error = std::get_if<Error>(&advanced)) {
        closed_ = true;
        return *error;
    }
    for (const auto id : {carrier_body_, fighter_body_}) {
        if (id.world && !pilot::fits_native_position(live(id).position_metres)) {
            closed_ = true;
            return Error::overflow;
        }
    }
    FighterTick result;
    if (pending_) {
        applied_ = pending_->sequence;
        result.applied = FighterTick::Applied{
            pending_->lease, {std::get<Tick>(advanced), applied_, pilot::Verdict::applied}};
        pending_.reset();
    }
    if (peer_.admission && lease_.vessel == fighter_ && !within(link_metres)) {
        const auto home = request(peer_, lease_, Action::carrier);
        if (const auto *error = std::get_if<Error>(&home)) {
            revoke(peer_);
            return *error;
        }
    }
    if (peer_.admission)
        result.snapshot = publish();
    return result;
}
} // namespace ngen::server
