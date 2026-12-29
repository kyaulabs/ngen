#include "pilot_authority.hpp"
#include "checkpoint_digest.hpp"
#include "net/protocol/pilot_bytes.hpp"
#include <algorithm>
#include <new>
#include <utility>

namespace ngen::server {
namespace {
constexpr std::array<unsigned char, 4> header{'N', 'P', 'C', 1};
constexpr auto payload =
    header.size() + 4 * sizeof(std::uint64_t) + 3 * sizeof(double) + 10 * sizeof(float);
using detail::checksum;
using detail::Digest;
static_assert(payload + Digest{}.size() == pilot::Checkpoint{}.size());

bool valid(Seat seat, AuthorityInstance instance, InputWindow window) {
    return seat.identity && seat.vessel && instance.value && window.ticks &&
           window.ticks <= InputWindow::capacity;
}
} // namespace

PilotAuthority::PilotAuthority(Seat seat, AuthorityInstance instance,
                               std::unique_ptr<flight::Flight> flight, InputWindow window,
                               bool empty_space)
    : control_(seat, instance, window), flight_(std::move(flight)), empty_space_(empty_space) {}

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::create(Seat seat, AuthorityInstance instance,
                       std::span<const physics::Box> obstacles, InputWindow window) try {
    if (!valid(seat, instance, window))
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
        new PilotAuthority(seat, instance, std::move(flight), window, obstacles.empty()));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<pilot::Checkpoint> PilotAuthority::stop() {
    if (closed_)
        return Error::closed;
    if (!empty_space_)
        return Error::invalid;
    const auto state = flight_->snapshot();
    if (state.tick.value == UINT64_MAX)
        return Error::overflow;
    pilot::Checkpoint bytes{};
    std::ranges::copy(header, bytes.begin());
    pilot::detail::Writer out(std::span{bytes}.subspan(header.size()));
    out.write(control_.seat.identity);
    out.write(control_.seat.vessel);
    out.write(control_.instance.value);
    out.write(state.tick.value);
    out.real(state.body.position_metres);
    out.real(state.body.rotation_xyzw);
    out.real(state.body.velocity_mps);
    out.real(state.body.angular_velocity_rps);
    Digest digest{};
    if (!checksum(std::span{bytes}.first(payload), digest))
        return Error::closed;
    std::ranges::copy(digest, bytes.begin() + payload);
    control_.clear();
    closed_ = true;
    return bytes;
}

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::restore(Seat seat, AuthorityInstance instance, Tick expected,
                        std::span<const unsigned char> checkpoint, InputWindow window) try {
    if (!valid(seat, instance, window) || checkpoint.size() != pilot::Checkpoint{}.size() ||
        !std::ranges::equal(checkpoint.first(header.size()), header))
        return Error::invalid;
    Digest digest{};
    if (!checksum(checkpoint.first(payload), digest) ||
        !std::ranges::equal(checkpoint.subspan(payload), digest))
        return Error::invalid;
    pilot::detail::Reader in(checkpoint.subspan(header.size()));
    if (in.read<std::uint64_t>() != seat.identity || in.read<std::uint64_t>() != seat.vessel)
        return Error::invalid;
    const auto previous = in.read<std::uint64_t>();
    const Tick tick{in.read<std::uint64_t>()};
    if (!previous || previous == instance.value || !tick.value || tick.value == UINT64_MAX)
        return Error::invalid;
    if (tick != expected)
        return Error::stale;
    flight::ShipDefinition ship;
    physics::InitialMotion motion;
    in.real(ship.hull.position_metres);
    in.real(motion.rotation_xyzw);
    in.real(motion.velocity_mps);
    in.real(motion.angular_velocity_rps);
    if (!pilot::fits_native_position(ship.hull.position_metres))
        return Error::invalid;
    auto opened = flight::Flight::create_direct(ship, motion, {}, tick);
    if (const auto *error = std::get_if<Error>(&opened))
        return *error;
    return std::unique_ptr<PilotAuthority>(new PilotAuthority(
        seat, instance, std::get<std::unique_ptr<flight::Flight>>(std::move(opened)), window,
        true));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<pilot::Snapshot> PilotAuthority::grant(net::Peer peer) {
    if (closed_)
        return Error::closed;
    return control_.grant(peer, flight_->snapshot().body);
}

Result<pilot::Snapshot> PilotControl::grant(net::Peer peer, const physics::BodyState &body) {
    if (peer.identity != seat.identity || !peer.admission || !valid(seat, instance, window_))
        return Error::invalid;
    if (peer_.admission)
        return peer_ == peer ? Result<pilot::Snapshot>{publish(body)}
                             : Result<pilot::Snapshot>{Error::busy};
    if (peer.admission <= lease_version_)
        return Error::stale;
    lease_version_ = peer.admission;
    peer_ = peer;
    applied_ = {};
    return publish(body);
}

void PilotAuthority::revoke(net::Peer peer) { control_.revoke(peer); }

void PilotControl::revoke(net::Peer peer) {
    if (peer_.admission && peer == peer_)
        clear();
}

void PilotControl::clear() {
    pending_ = {};
    peer_ = {};
}

bool PilotControl::controls(net::Peer peer, pilot::Lease lease) const {
    return peer_.admission && peer == peer_ &&
           lease == pilot::Lease{instance.value, lease_version_, seat.vessel};
}

std::optional<pilot::Receipt> PilotAuthority::submit(net::Peer peer,
                                                     std::span<const unsigned char> frame) {
    return control_.submit(closed_ ? net::Peer{} : peer, flight_->snapshot().tick, frame);
}

std::optional<pilot::Receipt> PilotControl::submit(net::Peer peer, Tick tick,
                                                   std::span<const unsigned char> frame) {
    const auto decoded = pilot::decode_input(frame);
    const auto *input = std::get_if<pilot::Input>(&decoded);
    if (!input)
        return pilot::Receipt{tick, 0, pilot::Verdict::malformed};
    const auto refuse = [&](pilot::Verdict why) {
        return pilot::Receipt{tick, input->sequence, why};
    };
    if (!controls(peer, input->lease))
        return refuse(pilot::Verdict::denied);
    const auto slots = std::span{pending_}.first(window_.ticks);
    if (input->sequence <= applied_.sequence || std::ranges::any_of(slots, [&](const auto &queued) {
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
    const auto submitted = flight_->submit({tick, tick.value, prior.entity, control_.intent(tick)});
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
    return control_.complete(state.body);
}

PilotControl::History PilotControl::history() const {
    return {{instance.value, lease_version_, seat.vessel},
            peer_.admission != 0,
            applied_.sequence ? std::optional{applied_} : std::nullopt};
}

bool PilotControl::has_pending() const {
    return std::ranges::any_of(pending_, [](const auto &input) { return input.has_value(); });
}

flight::Pilot PilotControl::intent(Tick tick) const {
    if (!peer_.admission)
        return {};
    const auto &pending = pending_.at(tick.value % window_.ticks);
    return pending ? flight::Pilot{pending->thrust, pending->rotation, pending->brake}
                   : flight::Pilot{};
}

PilotTick PilotControl::complete(const physics::BodyState &body) {
    if (!peer_.admission)
        return {};
    const auto tick = body.tick;
    auto &pending = pending_.at(tick.value % window_.ticks);
    std::optional<pilot::Receipt> receipt;
    if (pending) {
        applied_ = *pending;
        receipt = pilot::Receipt{tick, applied_.sequence, pilot::Verdict::applied};
        pending.reset();
    }
    return {publish(body), receipt};
}

std::optional<pilot::Snapshot> PilotAuthority::snapshot() const {
    if (closed_)
        return {};
    return control_.snapshot(flight_->snapshot().body);
}

std::optional<pilot::Snapshot> PilotControl::snapshot(const physics::BodyState &body) const {
    if (!peer_.admission)
        return {};
    return publish(body);
}

pilot::Snapshot PilotControl::publish(const physics::BodyState &body) const {
    return pilot::Snapshot{{instance.value, lease_version_, seat.vessel},
                           body.tick,
                           applied_.sequence,
                           body.frame.id,
                           body.frame.epoch,
                           body.position_metres,
                           body.rotation_xyzw,
                           body.velocity_mps,
                           body.angular_velocity_rps};
}
} // namespace ngen::server
