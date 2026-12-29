#include "encounter_authority.hpp"
#include "checkpoint_digest.hpp"
#include "net/protocol/pilot_bytes.hpp"
#include <algorithm>
#include <fstream>
#include <new>
#include <utility>

namespace ngen::server {
namespace {
constexpr std::array<unsigned char, 4> header{'N', 'E', 'C', 2};
constexpr std::array<unsigned char, 4> migration_header{'N', 'E', 'R', 1};
constexpr std::array roles{combat::Ship::player, combat::Ship::rival};
constexpr std::size_t solver_offset =
    EncounterAuthority::Checkpoint{}.size() - EncounterAuthority::solver_capacity;

// The Linux transport build links Jolt statically. Native state is trusted
// same-executable data, never a portable or client-provided serialization.
std::optional<detail::Digest> executable_digest() {
    std::ifstream file("/proc/self/exe", std::ios::binary);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),
                                                                    EVP_MD_CTX_free);
    if (!file || !context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1)
        return {};
    std::array<char, 16384> block{};
    while (file) {
        file.read(block.data(), block.size());
        if (EVP_DigestUpdate(context.get(), block.data(),
                             static_cast<std::size_t>(file.gcount())) != 1)
            return {};
    }
    detail::Digest digest{};
    unsigned size{};
    if (file.bad() || !file.eof() || EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1 ||
        size != digest.size())
        return {};
    return digest;
}

const auto &build_id() {
    static const auto digest = executable_digest();
    return digest;
}

bool valid(EncounterAuthority::Transfer key) {
    const auto positive = [](std::uint64_t value) { return value && value <= INT64_MAX; };
    return positive(key.region) && positive(key.epoch) && positive(key.id);
}

bool fingerprint(EncounterField field, detail::Digest &digest) {
    std::array<unsigned char, 48 + 4 + EncounterField::limit * 44> bytes{};
    pilot::detail::Writer out(bytes);
    for (const auto &start : field.starts)
        out.real(start);
    out.write(static_cast<std::uint32_t>(field.obstacles.size()));
    for (const auto &box : field.obstacles) {
        if (box.dynamic)
            return false;
        out.real(box.half_extent_metres);
        out.real(box.position_metres);
        out.real(std::array{box.mass_kg});
    }
    return detail::checksum(bytes, digest);
}
} // namespace

Result<std::unique_ptr<EncounterAuthority>>
EncounterAuthority::create(Seats seats, AuthorityInstance instance, EncounterField field) {
    return open(seats, instance, {1}, field, {});
}

Result<std::unique_ptr<EncounterAuthority>>
EncounterAuthority::restore(Seats seats, AuthorityInstance instance, Tick expected,
                            const Digest &latest, std::span<const unsigned char> checkpoint,
                            EncounterField field) {
    Digest digest{};
    if (!expected.value || expected.value == UINT64_MAX ||
        checkpoint.size() != Checkpoint{}.size() || !detail::checksum(checkpoint, digest) ||
        digest != latest)
        return Error::invalid;
    return open(seats, instance, expected, field, checkpoint);
}

Result<std::unique_ptr<EncounterAuthority>>
EncounterAuthority::open(Seats seats, AuthorityInstance instance, Tick tick, EncounterField field,
                         std::span<const unsigned char> bytes) try {
    if (!instance.value || !seats[0].identity || !seats[1].identity || !seats[0].vessel ||
        !seats[1].vessel || seats[0].identity == seats[1].identity ||
        seats[0].vessel == seats[1].vessel)
        return Error::invalid;
    if (field.obstacles.size() > EncounterField::limit)
        return Error::capacity;
    Digest layout{};
    const auto &build = build_id();
    if (!build || !fingerprint(field, layout))
        return Error::invalid;
    auto created = physics::World::create({}, tick, physics::World::Contact::buffered,
                                          roles.size() + field.obstacles.size());
    if (const auto *error = std::get_if<Error>(&created))
        return *error;
    auto owner = std::unique_ptr<EncounterAuthority>(new EncounterAuthority(
        seats, instance, std::get<std::unique_ptr<physics::World>>(std::move(created))));
    owner->layout_ = layout;
    for (std::size_t i = 0; i < field.obstacles.size(); ++i) {
        const auto result = owner->world_->add_box(field.obstacles[i]);
        if (const auto *error = std::get_if<Error>(&result))
            return *error;
        owner->obstacles_[i] = std::get<physics::BodyId>(result);
    }
    // Recreate every slot in original order before replaying losses. Native
    // body IDs appear in contact pairs, including on the tick of retirement.
    for (std::size_t i = 0; i < seats.size(); ++i) {
        owner->controls_[i] = std::get<security::Control>(owner->game_.connect(roles[i]));
        auto hull = flight::ShipDefinition{}.hull;
        hull.position_metres = field.starts[i];
        const auto body = owner->world_->add_clear_box(hull);
        if (const auto *error = std::get_if<Error>(&body))
            return *error;
        owner->bodies_[i] = std::get<physics::BodyId>(body);
    }
    if (bytes.empty())
        return owner;
    if (!std::ranges::equal(bytes.first(header.size()), header) ||
        !std::ranges::equal(bytes.subspan(header.size(), build->size()), *build) ||
        !std::ranges::equal(bytes.subspan(header.size() + build->size(), layout.size()), layout))
        return Error::invalid;
    pilot::detail::Reader in(bytes.subspan(header.size() + build->size() + layout.size()));
    const auto previous = in.read<std::uint64_t>();
    if (!previous || previous >= instance.value)
        return Error::invalid;
    if (in.read<std::uint64_t>() != tick.value)
        return Error::stale;
    for (const auto seat : seats)
        if (in.read<std::uint64_t>() != seat.identity || in.read<std::uint64_t>() != seat.vessel)
            return Error::invalid;
    const auto length = in.read<std::uint32_t>();
    if (!length || length > solver_capacity || !owner->replay(bytes.subspan(prefix + 4), tick))
        return Error::invalid;
    owner->retire_losses();
    if (owner->closed_)
        return Error::closed;
    const auto restored =
        owner->world_->restore_trusted_solver(bytes.subspan(solver_offset, length));
    if (const auto *error = std::get_if<Error>(&restored))
        return *error;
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

Result<EncounterAuthority::Migration> EncounterAuthority::quiesce(Transfer transfer) {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    if (!valid(transfer))
        return Error::invalid;
    // Encounter pilots accept only the next tick. Even a zero-thrust command
    // must complete, and stepping either ship advances the entire domain.
    if (std::ranges::any_of(pilots_, &PilotControl::has_pending)) {
        const auto finished = step();
        if (const auto *error = std::get_if<Error>(&finished)) {
            closed_ = true;
            return *error;
        }
    }
    const std::array history{pilots_[0].history(), pilots_[1].history()};
    const auto saved = stop();
    if (const auto *error = std::get_if<Error>(&saved))
        return *error;
    const auto frame = std::get<coordinates::Frame>(world_->frame()).stamp;
    Migration result;
    if (frame.tick.value > INT64_MAX)
        return Error::overflow;
    result.tick = frame.tick;
    pilot::detail::Writer out(result.bytes);
    for (const auto byte : migration_header)
        out.write(byte);
    out.write(transfer.region);
    out.write(transfer.epoch);
    out.write(transfer.id);
    out.write(frame.id);
    out.write(frame.epoch);
    for (const auto &entry : history) {
        out.write(entry.lease.version);
        out.write(static_cast<unsigned char>(entry.active));
        const auto wire = entry.applied ? std::get<pilot::InputWire>(pilot::encode(*entry.applied))
                                        : pilot::InputWire{};
        for (const auto byte : wire)
            out.write(byte);
    }
    std::ranges::copy(std::get<Cut>(saved).bytes, result.bytes.begin() + Migration::metadata);
    if (!detail::checksum(result.bytes, result.digest))
        return Error::closed;
    return result;
}

Result<EncounterAuthority::Recovered>
EncounterAuthority::recover(Transfer transfer, Seats seats, AuthorityInstance instance,
                            Tick expected, const Digest &latest,
                            std::span<const unsigned char> payload, EncounterField field) {
    Digest digest{};
    if (!valid(transfer) || !expected.value || expected.value > INT64_MAX ||
        payload.size() != Migration{}.bytes.size() ||
        !std::ranges::equal(payload.first(migration_header.size()), migration_header) ||
        !detail::checksum(payload, digest) || digest != latest)
        return Error::invalid;
    const auto checkpoint = payload.subspan(Migration::metadata);
    pilot::detail::Reader binding(checkpoint.subspan(header.size() + 2 * digest.size()));
    const auto source = binding.read<std::uint64_t>();
    pilot::detail::Reader in(payload.subspan(migration_header.size()));
    const Transfer stored{in.read<std::uint64_t>(), in.read<std::uint64_t>(),
                          in.read<std::uint64_t>()};
    if (stored != transfer)
        return Error::stale;
    Recovered result;
    result.frame = {in.read<std::uint64_t>(), in.read<std::uint64_t>(), expected};
    if (!result.frame.id || result.frame.epoch != 1)
        return Error::invalid;
    for (std::size_t i = 0; i < seats.size(); ++i) {
        auto &entry = result.pilots[i];
        entry.lease = {source, in.read<std::uint64_t>(), seats[i].vessel};
        const auto active = in.byte();
        if (active > 1 || (active && !entry.lease.version))
            return Error::invalid;
        entry.active = active != 0;
        pilot::InputWire wire{};
        for (auto &byte : wire)
            byte = in.byte();
        if (wire == pilot::InputWire{})
            continue;
        const auto decoded = pilot::decode_input(wire);
        const auto *input = std::get_if<pilot::Input>(&decoded);
        if (!input || input->lease != entry.lease || input->tick > expected)
            return Error::invalid;
        entry.applied = *input;
    }
    auto restored = open(seats, instance, expected, field, checkpoint);
    if (const auto *error = std::get_if<Error>(&restored))
        return *error;
    result.owner = std::get<std::unique_ptr<EncounterAuthority>>(std::move(restored));
    return result;
}

Result<EncounterAuthority::Cut> EncounterAuthority::stop() {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    closed_ = true;
    for (auto &pilot : pilots_)
        pilot.clear();
    return record();
}

Result<EncounterAuthority::Cut> EncounterAuthority::capture() const {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    return record();
}

Result<EncounterAuthority::Cut> EncounterAuthority::record() const {
    const auto tick = game_.boundary().tick;
    if (tick.value == UINT64_MAX || instance_.value == UINT64_MAX)
        return Error::overflow;
    const auto &build = build_id();
    if (!build)
        return Error::closed;
    Cut saved;
    auto &bytes = saved.bytes;
    const auto recorded = world_->save_solver(std::span{bytes}.subspan(solver_offset));
    if (const auto *error = std::get_if<Error>(&recorded))
        return *error;
    auto output = std::ranges::copy(header, bytes.begin()).out;
    output = std::ranges::copy(*build, output).out;
    std::ranges::copy(layout_, output);
    pilot::detail::Writer out(std::span{bytes}.subspan(header.size() + 2 * layout_.size()));
    out.write(instance_.value);
    out.write(tick.value);
    for (const auto seat : seats_) {
        out.write(seat.identity);
        out.write(seat.vessel);
    }
    out.write(static_cast<std::uint32_t>(std::get<std::size_t>(recorded)));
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

Result<EncounterAuthority::Contacts> EncounterAuthority::contacts() const {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    Contacts result;
    if (bodies_[0].world && bodies_[1].world)
        result.pair = std::get<bool>(world_->in_contact(bodies_[0], bodies_[1]));
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (!bodies_[i].world)
            continue;
        result.obstacle[i] = std::ranges::any_of(obstacles_, [&](physics::BodyId id) {
            return id.world && std::get<bool>(world_->in_contact(bodies_[i], id));
        });
    }
    return result;
}

std::size_t EncounterAuthority::index(net::Peer peer) const {
    const auto seat = std::ranges::find(seats_, peer.identity, &Seat::identity);
    return static_cast<std::size_t>(seat - seats_.begin());
}

Result<pilot::Snapshot> EncounterAuthority::grant(net::Peer peer) {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    const auto i = index(peer);
    if (i == seats_.size() || !bodies_[i].world)
        return Error::invalid;
    return pilots_[i].grant(peer, std::get<physics::BodyState>(world_->state(bodies_[i])));
}

void EncounterAuthority::revoke(net::Peer peer) {
    if (thread_ != std::this_thread::get_id())
        return;
    const auto i = index(peer);
    if (i < seats_.size())
        pilots_[i].revoke(peer);
}

std::optional<pilot::Receipt> EncounterAuthority::submit(net::Peer peer,
                                                         std::span<const unsigned char> frame) {
    if (thread_ != std::this_thread::get_id())
        return pilot::Receipt{{}, 0, pilot::Verdict::denied};
    const auto i = index(peer);
    if (i == seats_.size())
        return pilot::Receipt{game_.boundary().tick, 0, pilot::Verdict::denied};
    return pilots_[i].submit(closed_ ? net::Peer{} : peer, game_.boundary().tick, frame);
}

Result<security::Verdict> EncounterAuthority::act(net::Peer peer, pilot::Lease lease, Tick expected,
                                                  security::Action action) {
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    const auto i = index(peer);
    if (i == seats_.size() || !pilots_[i].controls(peer, lease) ||
        expected != game_.boundary().tick)
        return Error::stale;
    const auto verdict = apply(i, action);
    if (std::holds_alternative<security::Verdict>(verdict))
        retire_losses();
    if (closed_)
        return Error::closed;
    return verdict;
}

void EncounterAuthority::retire_losses(Updates *updates) {
    for (std::size_t i = 0; i < roles.size(); ++i) {
        if (!bodies_[i].world || game_.alive(roles[i]))
            continue;
        if (std::holds_alternative<Error>(world_->retire(bodies_[i]))) {
            closed_ = true;
            return;
        }
        bodies_[i] = {};
        pilots_[i].clear();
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
    if (thread_ != std::this_thread::get_id())
        return Error::order;
    if (closed_)
        return Error::closed;
    const auto upcoming = next(game_.boundary().tick);
    if (const auto *error = std::get_if<Error>(&upcoming))
        return *error;
    const auto tick = std::get<Tick>(upcoming);
    // Wrenches and the native step cannot be rolled back. Publish neither
    // seat and refuse further checkpoints on a partial failure.
    closed_ = true;
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (!bodies_[i].world)
            continue;
        const auto driven = flight::apply_direct(*world_, bodies_[i], {}, pilots_[i].intent(tick));
        if (const auto *error = std::get_if<Error>(&driven))
            return *error;
    }
    const auto advanced = world_->step();
    if (const auto *error = std::get_if<Error>(&advanced))
        return *error;
    Updates updates;
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (!bodies_[i].world)
            continue;
        const auto body = std::get<physics::BodyState>(world_->state(bodies_[i]));
        if (!pilot::fits_native_position(body.position_metres))
            return Error::overflow;
        updates[i] = pilots_[i].complete(body);
    }
    (void)game_.advance(tick);
    closed_ = false;
    retire_losses(&updates);
    if (closed_)
        return Error::closed;
    return updates;
}
} // namespace ngen::server
