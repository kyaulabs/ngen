#include "encounter_authority.hpp"
#include "checkpoint_digest.hpp"
#include "net/protocol/pilot_bytes.hpp"
#include <algorithm>
#include <new>
#include <utility>

namespace ngen::server {
namespace {
constexpr std::array<unsigned char, 4> header{'N', 'E', 'C', 1};
constexpr auto hull_size = pilot::Checkpoint{}.size();
constexpr std::size_t prefix = header.size() + 2 * hull_size;
constexpr std::array roles{combat::Ship::player, combat::Ship::rival};

// A lost seat still binds its pilot, vessel, owner and completed tick, but
// no longer has motion. Never reconstruct a body for it, even temporarily.
constexpr std::array<unsigned char, 4> retired{'N', 'E', 'D', 1};
pilot::Checkpoint loss_record(Seat seat, AuthorityInstance instance, Tick tick) {
    pilot::Checkpoint bytes{};
    std::ranges::copy(retired, bytes.begin());
    pilot::detail::Writer out(std::span{bytes}.subspan(retired.size()));
    out.write(instance.value);
    out.write(seat.identity);
    out.write(seat.vessel);
    out.write(tick.value);
    return bytes;
}
} // namespace

Result<std::unique_ptr<EncounterAuthority>> EncounterAuthority::create(Seats seats,
                                                                       AuthorityInstance instance) {
    return open(seats, instance, {}, {});
}

Result<std::unique_ptr<EncounterAuthority>>
EncounterAuthority::restore(Seats seats, AuthorityInstance instance, Tick expected,
                            const Digest &latest, std::span<const unsigned char> checkpoint) {
    Digest digest{};
    if (!expected.value || expected.value == UINT64_MAX ||
        checkpoint.size() != Checkpoint{}.size() ||
        !std::ranges::equal(checkpoint.first(header.size()), header) ||
        !detail::checksum(checkpoint, digest) || digest != latest)
        return Error::invalid;
    return open(seats, instance, expected, checkpoint);
}

Result<std::unique_ptr<EncounterAuthority>>
EncounterAuthority::open(Seats seats, AuthorityInstance instance, Tick tick,
                         std::span<const unsigned char> bytes) try {
    if (!instance.value || seats[0].identity == seats[1].identity ||
        seats[0].vessel == seats[1].vessel)
        return Error::invalid;
    auto owner = std::unique_ptr<EncounterAuthority>(new EncounterAuthority(seats, instance));
    for (std::size_t i = 0; i < roles.size(); ++i)
        owner->controls_[i] = std::get<security::Control>(owner->game_.connect(roles[i]));
    if (!bytes.empty() && !owner->replay(bytes.subspan(prefix), tick))
        return Error::invalid;
    for (std::size_t i = 0; i < seats.size(); ++i) {
        const auto slot =
            bytes.empty() ? bytes : bytes.subspan(header.size() + i * hull_size, hull_size);
        if (!owner->game_.alive(roles[i])) {
            pilot::detail::Reader in(slot.subspan(retired.size()));
            const AuthorityInstance previous{in.read<std::uint64_t>()};
            if (!previous.value || previous.value == instance.value ||
                !std::ranges::equal(slot, loss_record(seats[i], previous, tick)))
                return Error::invalid;
            continue;
        }
        auto flight = bytes.empty() ? PilotAuthority::create(seats[i], instance)
                                    : PilotAuthority::restore(seats[i], instance, tick, slot);
        if (const auto *error = std::get_if<Error>(&flight))
            return *error;
        owner->flights_[i] = std::get<std::unique_ptr<PilotAuthority>>(std::move(flight));
    }
    return owner;
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

bool EncounterAuthority::replay(std::span<const unsigned char> history, Tick tick) {
    pilot::detail::Reader in(history);
    const auto count = in.read<std::uint32_t>();
    if (count > capacity)
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        const Tick when{in.read<std::uint64_t>()};
        const auto actor = in.byte();
        const security::Action action{static_cast<security::Source>(in.byte()),
                                      static_cast<combat::Ship>(in.byte()),
                                      static_cast<security::Spread>(in.byte())};
        const auto prior = game_.boundary().tick;
        if (actor >= seats_.size() || when < prior || when > tick)
            return false;
        if (when > prior)
            (void)game_.advance(when);
        if (std::holds_alternative<Error>(apply(actor, action)))
            return false;
    }
    if (tick > game_.boundary().tick)
        (void)game_.advance(tick);
    return true;
}

Result<EncounterAuthority::Cut> EncounterAuthority::stop() {
    if (closed_)
        return Error::closed;
    closed_ = true;
    Cut saved;
    auto &bytes = saved.bytes;
    std::ranges::copy(header, bytes.begin());
    auto output = bytes.begin() + header.size();
    const auto tick = game_.boundary().tick;
    if (tick.value == UINT64_MAX)
        return Error::overflow;
    for (std::size_t i = 0; i < flights_.size(); ++i) {
        if (!flights_[i]) {
            output = std::ranges::copy(loss_record(seats_[i], instance_, tick), output).out;
            continue;
        }
        const auto cut = flights_[i]->stop();
        if (const auto *error = std::get_if<Error>(&cut))
            return *error;
        output = std::ranges::copy(std::get<pilot::Checkpoint>(cut), output).out;
    }
    pilot::detail::Writer out(std::span{bytes}.subspan(prefix));
    out.write(static_cast<std::uint32_t>(count_));
    for (const auto &order : std::span{orders_}.first(count_)) {
        out.write(order.tick.value);
        out.write(order.actor);
        out.write(static_cast<unsigned char>(order.action.source));
        out.write(static_cast<unsigned char>(order.action.target));
        out.write(static_cast<unsigned char>(order.action.spread));
    }
    if (!detail::checksum(bytes, saved.digest))
        return Error::closed;
    return saved;
}

std::size_t EncounterAuthority::index(net::Peer peer) const {
    const auto seat = std::ranges::find(seats_, peer.identity, &Seat::identity);
    return static_cast<std::size_t>(seat - seats_.begin());
}

Result<pilot::Snapshot> EncounterAuthority::grant(net::Peer peer) {
    if (closed_)
        return Error::closed;
    const auto i = index(peer);
    if (i == seats_.size() || !flights_[i])
        return Error::invalid;
    return flights_[i]->grant(peer);
}

void EncounterAuthority::revoke(net::Peer peer) {
    const auto i = index(peer);
    if (i < seats_.size() && flights_[i])
        flights_[i]->revoke(peer);
}

std::optional<pilot::Receipt> EncounterAuthority::submit(net::Peer peer,
                                                         std::span<const unsigned char> frame) {
    const auto i = index(peer);
    if (closed_ || i == seats_.size() || !flights_[i]) {
        const auto decoded = pilot::decode_input(frame);
        const auto *input = std::get_if<pilot::Input>(&decoded);
        return pilot::Receipt{game_.boundary().tick, input ? input->sequence : 0,
                              pilot::Verdict::denied};
    }
    return flights_[i]->submit(peer, frame);
}

Result<security::Verdict> EncounterAuthority::act(net::Peer peer, pilot::Lease lease, Tick expected,
                                                  security::Action action) {
    if (closed_)
        return Error::closed;
    const auto i = index(peer);
    if (i == seats_.size() || !flights_[i] || !peer.admission || peer.admission != lease.version ||
        expected != game_.boundary().tick)
        return Error::stale;
    const auto current = flights_[i]->snapshot();
    if (!current || current->lease != lease)
        return Error::stale;
    const auto verdict = apply(i, action);
    if (std::holds_alternative<security::Verdict>(verdict))
        retire_losses();
    return verdict;
}

void EncounterAuthority::retire_losses(Updates *updates) {
    for (std::size_t i = 0; i < roles.size(); ++i) {
        if (game_.alive(roles[i]))
            continue;
        flights_[i].reset();
        if (updates)
            (*updates)[i].snapshot.reset();
    }
}

Result<security::Verdict> EncounterAuthority::apply(std::size_t actor, security::Action action) {
    if (count_ == capacity)
        return Error::capacity;
    const auto boundary = game_.boundary();
    const auto verdict = game_.act(controls_[actor], boundary, action);
    if (std::holds_alternative<security::Verdict>(verdict))
        orders_[count_++] = {boundary.tick, static_cast<unsigned char>(actor), action};
    return verdict;
}

Result<EncounterAuthority::Updates> EncounterAuthority::step() {
    if (closed_)
        return Error::closed;
    const auto tick = next(game_.boundary().tick);
    if (const auto *error = std::get_if<Error>(&tick))
        return *error;
    Updates updates;
    for (std::size_t i = 0; i < flights_.size(); ++i) {
        if (!flights_[i])
            continue;
        auto result = flights_[i]->step();
        if (const auto *error = std::get_if<Error>(&result)) {
            closed_ = true;
            return *error;
        }
        updates[i] = std::get<PilotTick>(result);
    }
    (void)game_.advance(std::get<Tick>(tick));
    retire_losses(&updates);
    return updates;
}
} // namespace ngen::server
