#include "net/pilot_session.hpp"
#include "client/prediction/pilot.hpp"
#include "server/pilot_authority.hpp"
#include <algorithm>
#include <new>
#include <openssl/rand.h>
#include <utility>

namespace ngen::net {
namespace {
constexpr auto obstacle_capacity = navigation::Session::obstacle_capacity;
static_assert(obstacle_capacity + 1 == physics::World::body_capacity);
static_assert(PilotAuthority::maximum_input_window == server::InputWindow::capacity);
static_assert(PilotPrediction::capacity == client::PilotPrediction::capacity);

std::array<physics::Box, obstacle_capacity>
copy_obstacles(std::span<const navigation::StaticBox> obstacles) {
    std::array<physics::Box, obstacle_capacity> native{};
    std::ranges::transform(obstacles, native.begin(), [](const auto &box) {
        return physics::Box{box.half_extent_metres, box.position_metres, 1000, false};
    });
    return native;
}
} // namespace

PilotAuthority::PilotAuthority(std::unique_ptr<server::PilotAuthority> authority)
    : authority_(std::move(authority)) {}
PilotAuthority::~PilotAuthority() = default;

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::open(PilotSeat seat, std::span<const navigation::StaticBox> obstacles) {
    return open_impl(seat, obstacles, {}, std::nullopt);
}

Result<pilot::Checkpoint> PilotAuthority::stop() { return authority_->stop(); }

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::restore(PilotSeat seat, Tick expected, std::span<const unsigned char> checkpoint) {
    return open_impl(seat, {}, expected, checkpoint);
}

Result<std::unique_ptr<PilotAuthority>>
PilotAuthority::open_impl(PilotSeat seat, std::span<const navigation::StaticBox> obstacles,
                          Tick expected,
                          std::optional<std::span<const unsigned char>> checkpoint) try {
    if (obstacles.size() > obstacle_capacity)
        return Error::capacity;
    server::AuthorityInstance instance;
    if (RAND_bytes(reinterpret_cast<unsigned char *>(&instance.value), sizeof(instance.value)) !=
            1 ||
        !instance.value)
        return Error::closed;
    const auto native = copy_obstacles(obstacles);
    const server::Seat binding{seat.identity, seat.vessel};
    const server::InputWindow window{seat.input_window_ticks};
    auto created =
        checkpoint
            ? server::PilotAuthority::restore(binding, instance, expected, *checkpoint, window)
            : server::PilotAuthority::create(binding, instance,
                                             std::span{native}.first(obstacles.size()), window);
    if (const auto *error = std::get_if<Error>(&created))
        return *error;
    return std::unique_ptr<PilotAuthority>(
        new PilotAuthority(std::get<std::unique_ptr<server::PilotAuthority>>(std::move(created))));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<pilot::Snapshot> PilotAuthority::grant(Peer peer) { return authority_->grant(peer); }
void PilotAuthority::revoke(Peer peer) { authority_->revoke(peer); }
std::optional<pilot::Receipt> PilotAuthority::submit(Peer peer,
                                                     std::span<const unsigned char> frame) {
    return authority_->submit(peer, frame);
}
Result<PilotStep> PilotAuthority::step() {
    const auto stepped = authority_->step();
    if (const auto *native = std::get_if<server::PilotTick>(&stepped))
        return PilotStep{native->snapshot, native->receipt};
    return std::get<Error>(stepped);
}
std::optional<pilot::Snapshot> PilotAuthority::snapshot() const { return authority_->snapshot(); }

PilotPrediction::PilotPrediction(std::unique_ptr<client::PilotPrediction> prediction)
    : prediction_(std::move(prediction)) {}
PilotPrediction::~PilotPrediction() = default;
Result<std::unique_ptr<PilotPrediction>>
PilotPrediction::open(const pilot::Snapshot &initial,
                      std::span<const navigation::StaticBox> obstacles) try {
    if (obstacles.size() > obstacle_capacity)
        return Error::capacity;
    const auto native = copy_obstacles(obstacles);
    auto opened = client::PilotPrediction::open(initial, std::span{native}.first(obstacles.size()));
    if (const auto *error = std::get_if<Error>(&opened))
        return *error;
    return std::unique_ptr<PilotPrediction>(
        new PilotPrediction(std::get<std::unique_ptr<client::PilotPrediction>>(std::move(opened))));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}
Result<pilot::Input> PilotPrediction::predict(navigation::Pilot intent) {
    return prediction_->predict({intent.thrust, intent.rotation, intent.brake});
}
Result<Correction> PilotPrediction::reconcile(const pilot::Snapshot &snapshot) {
    const auto corrected = prediction_->reconcile(snapshot);
    if (const auto *native = std::get_if<client::Correction>(&corrected))
        return Correction{native->replayed, native->retired, native->metres};
    return std::get<Error>(corrected);
}
pilot::Snapshot PilotPrediction::predicted() const { return prediction_->predicted(); }
} // namespace ngen::net
