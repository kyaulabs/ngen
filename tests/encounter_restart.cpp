#include "encounter_handoff.hpp"
#include "encounter_retention.hpp"
#include "sdk_consumer/maintenance.hpp"
#include "server/encounter_authority.hpp"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cerrno>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <utility>

namespace {
using namespace ngen;
using combat::Ship;
using server::EncounterAuthority;
namespace pilot = net::pilot;
constexpr std::array seats{server::Seat{7, 42}, server::Seat{8, 43}};
constexpr net::Peer player{7, 1}, rival{8, 2};
constexpr security::Action shot{security::Source::projectile, Ship::rival, security::Spread::chain};

template <class T> T accepted(Result<T> result) {
    REQUIRE(std::holds_alternative<T>(result));
    return std::get<T>(std::move(result));
}

TEST_CASE("both pilots and the pending chain resume at one completed tick", "[encounter-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto a = accepted(owner->grant(player));
    const auto b = accepted(owner->grant(rival));
    REQUIRE_FALSE(
        owner->submit(player, accepted(pilot::encode(pilot::Input{a.lease, {2}, 1, {1}}))));
    REQUIRE_FALSE(
        owner->submit(rival, accepted(pilot::encode(pilot::Input{b.lease, {2}, 1, {-1}}))));
    const auto moved = accepted(owner->step());
    REQUIRE(accepted(owner->act(player, a.lease, {2}, shot)) == security::Verdict::crime);
    const auto saved = accepted(owner->stop());
    owner = accepted(EncounterAuthority::restore(seats, {12}, {2}, saved.digest, saved.bytes));
    const auto right = accepted(owner->grant({8, 1}));
    const auto left = accepted(owner->grant({7, 2}));
    const auto velocity = [](const server::PilotTick &update) {
        if (!update.snapshot)
            throw std::logic_error("moving pilot did not receive a snapshot");
        return update.snapshot->velocity_mps;
    };
    CHECK(left.velocity_mps == velocity(moved[0]));
    CHECK(right.velocity_mps == velocity(moved[1]));
    const auto &reopened = owner->encounter();
    REQUIRE(reopened.crimes().size() == 1);
    accepted(owner->step());
    CHECK(reopened.health().rival.hull == 80);
    CHECK(reopened.health().bystander.hull == 100);
    accepted(owner->step());
    CHECK(reopened.health().bystander.hull == 80);
    CHECK(reopened.crimes().size() == 2);
}

constexpr EncounterAuthority::Transfer transfer{7, 1, 81};

TEST_CASE("migration is bound to one source epoch and transfer", "[migration]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto saved = accepted(owner->quiesce(transfer));
    const auto rejected = [&](EncounterAuthority::Transfer other) {
        return std::holds_alternative<Error>(
            EncounterAuthority::recover(other, seats, {12}, saved.tick, saved.digest, saved.bytes));
    };
    CHECK(rejected({8, 1, 81}));
    CHECK(rejected({7, 2, 81}));
    CHECK(rejected({7, 1, 82}));
    const auto resume = [&](Tick expected, std::span<const unsigned char> bytes) {
        return EncounterAuthority::recover(transfer, seats, {12}, expected, saved.digest, bytes);
    };
    CHECK(std::get<Error>(resume({2}, saved.bytes)) == Error::stale);
    CHECK(std::get<Error>(resume(saved.tick, std::span{saved.bytes}.first(16))) == Error::invalid);
    auto damaged = saved.bytes;
    damaged.back() ^= 1U;
    CHECK(std::get<Error>(resume(saved.tick, damaged)) == Error::invalid);
    CHECK(std::holds_alternative<Error>(
        EncounterAuthority::recover(transfer, seats, {11}, saved.tick, saved.digest, saved.bytes)));
}

TEST_CASE("migration completes both queued commands in a single shared step", "[migration]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto a = accepted(owner->grant(player));
    const auto b = accepted(owner->grant(rival));
    const pilot::Input left{a.lease, {2}, 17, {1}};
    const pilot::Input right{b.lease, {2}, 29, {-1}};
    REQUIRE_FALSE(owner->submit(player, accepted(pilot::encode(left))));
    REQUIRE_FALSE(owner->submit(rival, accepted(pilot::encode(right))));
    accepted(owner->act(player, a.lease, {1}, shot));
    const auto saved = accepted(owner->quiesce(transfer));
    REQUIRE(owner->encounter().boundary().tick == Tick{2});
    CHECK(std::get<Error>(owner->step()) == Error::closed);
    CHECK(std::get<Error>(owner->grant(player)) == Error::closed);
    auto migration = accepted(
        EncounterAuthority::recover(transfer, seats, {12}, {2}, saved.digest, saved.bytes));
    CHECK(migration.pilots[0].applied == left);
    CHECK(migration.pilots[1].applied == right);
    auto &recovered = migration.owner;
    CHECK(accepted(recovered->grant(player)).velocity_mps[0] > 0);
    CHECK(accepted(recovered->grant(rival)).velocity_mps[0] < 0);
    CHECK(recovered->encounter().health().rival.hull == 80);
    CHECK(recovered->encounter().health().bystander.hull == 100);
}

TEST_CASE("migration does not invent a tick when a queued input was revoked", "[migration]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto joined = accepted(owner->grant(player));
    const pilot::Input command{joined.lease, {2}, 11, {1}};
    REQUIRE_FALSE(owner->submit(player, accepted(pilot::encode(command))));
    owner->revoke(player);
    const auto saved = accepted(owner->quiesce(transfer));
    CHECK(owner->encounter().boundary().tick == joined.tick);
    const auto restored = accepted(
        EncounterAuthority::recover(transfer, seats, {12}, joined.tick, saved.digest, saved.bytes));
    CHECK_FALSE(restored.pilots[0].active);
    CHECK(restored.pilots[0].lease == joined.lease);
    CHECK_FALSE(restored.pilots[0].applied);
    CHECK(std::get<Error>(owner->quiesce(transfer)) == Error::closed);
}

TEST_CASE("migration retains the last applied input and source frame without reviving control",
          "[migration]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto initial = accepted(owner->grant(rival));
    const pilot::Input coast{initial.lease, {2}, 31};
    REQUIRE_FALSE(owner->submit(rival, accepted(pilot::encode(coast))));
    const auto saved = accepted(owner->quiesce(transfer));
    auto restored = accepted(
        EncounterAuthority::recover(transfer, seats, {12}, {2}, saved.digest, saved.bytes));
    const auto &source = restored.pilots[1];
    REQUIRE(source.applied == coast);
    CHECK(source.active);
    CHECK(source.lease == initial.lease);
    CHECK(restored.frame == coordinates::FrameStamp{initial.frame, initial.frame_epoch, {2}});
    const auto fresh = accepted(restored.owner->grant(rival));
    CHECK(fresh.lease != initial.lease);
    CHECK(fresh.applied_sequence == 0);
    CHECK_FALSE(accepted(restored.owner->step())[1].receipt);
}

TEST_CASE("retaining flight does not retire control or absorb a later action", "[live-cut]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto state = accepted(owner->grant(player));
    const auto flight = accepted(owner->capture());
    REQUIRE(accepted(owner->act(player, state.lease, state.tick, shot)) ==
            security::Verdict::crime);
    const auto attack = accepted(owner->capture());
    REQUIRE(attack.digest != flight.digest);
    const pilot::Input input{state.lease, {2}, 1, {1}};
    REQUIRE_FALSE(owner->submit(player, accepted(pilot::encode(input))));
    REQUIRE(accepted(owner->step())[0].receipt == pilot::Receipt{{2}, 1, pilot::Verdict::applied});
    const auto restore = [&](const EncounterAuthority::Cut &cut) {
        return accepted(
            EncounterAuthority::restore(seats, {12}, state.tick, cut.digest, cut.bytes));
    };
    REQUIRE(restore(flight)->encounter().crimes().empty());
    auto armed = restore(attack);
    REQUIRE(armed->encounter().crimes().size() == 1);
    accepted(armed->step());
    REQUIRE(armed->encounter().health().rival.hull == 80);
    accepted(owner->stop());
    CHECK(std::get<Error>(owner->capture()) == Error::closed);
}

TEST_CASE("one pending shot fills the queue before another step can run", "[live-cut]") {
    using namespace ngen::test::loopback;
    Child launcher([](int fd) {
        const auto flight = receive_value<Publication>(fd);
        check(receive_value<char>(fd) == 'f' && !control_ready(fd), "more than one in flight");
        check(send_value(fd, flight.ticket), "flight reply");
        const auto attack = receive_value<Publication>(fd);
        check(attack.ticket.tick == flight.ticket.tick &&
                  attack.ticket.digest != flight.ticket.digest &&
                  attack.ticket.serial == flight.ticket.serial + 1 && send_value(fd, attack.ticket),
              "missing distinct same-tick publication");
    });
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto state = accepted(owner->grant(player));
    Retention queue(launcher.channel, *owner, {11});
    const auto step = [&] { return accepted(owner->step()); };
    REQUIRE(queue.stage(step));
    REQUIRE(queue.stage([&] { return accepted(owner->act(player, state.lease, {2}, shot)); }));
    REQUIRE_FALSE(queue.stage(step));
    REQUIRE(owner->encounter().boundary().tick == Tick{2});
    REQUIRE(send_value(launcher.channel, 'f'));
    const auto updates = std::get<EncounterAuthority::Updates>(queue.release());
    const auto &snapshot = updates[0].snapshot;
    if (snapshot)
        REQUIRE(snapshot->tick == Tick{2});
    else
        FAIL("flight publication lost its snapshot");
    REQUIRE(std::get<security::Verdict>(queue.release()) == security::Verdict::crime);
    launcher.join(3s);
}

TEST_CASE("a stale or missing reply closes confirmation even if a correct reply follows",
          "[live-cut]") {
    using namespace ngen::test::loopback;
    enum class Fault : std::uint8_t { lost, stale, digest };
    const auto fault = GENERATE(Fault::lost, Fault::stale, Fault::digest);
    Child launcher([fault](int fd) {
        const auto before = receive_value<Publication>(fd);
        check(send_value(fd, before.ticket), "initial reply");
        const auto attack = receive_value<Publication>(fd);
        if (fault == Fault::lost)
            return;
        auto reply = before.ticket;
        if (fault == Fault::digest)
            reply.serial = attack.ticket.serial;
        check(send_value(fd, reply) && send_value(fd, attack.ticket), "shot replies");
    });
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto state = accepted(owner->grant(player));
    Retention queue(launcher.channel, *owner, {11});
    REQUIRE(queue.stage([] { return std::monostate{}; }));
    REQUIRE(std::holds_alternative<std::monostate>(queue.release()));
    REQUIRE(
        queue.stage([&] { return accepted(owner->act(player, state.lease, state.tick, shot)); }));
    launcher.join(3s);
    REQUIRE_THROWS_AS(queue.release(), std::runtime_error);
    REQUIRE_THROWS_AS(queue.release(), std::runtime_error);
    REQUIRE_THROWS_AS(queue.stage([&] { return accepted(owner->step()); }), std::runtime_error);
    REQUIRE(owner->encounter().boundary().tick == state.tick);
}

TEST_CASE("a different valid save at the same tick cannot erase accepted aggression",
          "[encounter-restart]") {
    auto quiet = accepted(EncounterAuthority::create(seats, {11}));
    const auto earlier = accepted(quiet->stop());
    auto active = accepted(EncounterAuthority::create(seats, {11}));
    const auto joined = accepted(active->grant(player));
    accepted(active->act(player, joined.lease, joined.tick, shot));
    const auto latest = accepted(active->stop());
    const auto resume = [&](std::span<const unsigned char> bytes) {
        return EncounterAuthority::restore(seats, {12}, joined.tick, latest.digest, bytes);
    };
    REQUIRE(std::holds_alternative<Error>(resume(earlier.bytes)));
    CHECK(accepted(resume(latest.bytes))->encounter().crimes().size() == 1);
}

TEST_CASE("police loss ends control and cannot be undone by another restart",
          "[encounter-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto joined = accepted(owner->grant(player));
    accepted(owner->act(player, joined.lease, {1}, shot));
    while (owner->encounter().boundary().tick < Tick{301})
        accepted(owner->step());
    const auto arrival = accepted(owner->stop());
    owner =
        accepted(EncounterAuthority::restore(seats, {12}, {301}, arrival.digest, arrival.bytes));
    CHECK(owner->encounter().response(Ship::player) == security::Response{{1}, {301}});
    const auto resumed = accepted(owner->grant(player));
    while (owner->encounter().boundary().tick < Tick{600})
        accepted(owner->step());
    REQUIRE(owner->encounter().health().player.hull == 20);
    const auto due = accepted(pilot::encode(pilot::Input{resumed.lease, {601}, 1, {1}}));
    REQUIRE_FALSE(owner->submit(player, due));
    const auto loss = accepted(owner->step());
    CHECK(loss[0].receipt == pilot::Receipt{{601}, 1, pilot::Verdict::applied});
    CHECK(owner->encounter().response(Ship::player) == security::Response{{1}, {301}, {601}});
    CHECK(loss[0].snapshot == std::nullopt);
    const auto next = accepted(pilot::encode(pilot::Input{resumed.lease, {602}, 1, {1}}));
    CHECK(owner->submit(player, next) == pilot::Receipt{{601}, 1, pilot::Verdict::denied});
    const auto final = accepted(owner->stop());
    owner = accepted(EncounterAuthority::restore(seats, {13}, {601}, final.digest, final.bytes));
    CHECK(owner->encounter().health().player.hull == 0);
    CHECK(std::holds_alternative<Error>(owner->grant(player)));
    CHECK(accepted(owner->grant(rival)).tick == Tick{601});
}

TEST_CASE("the whole encounter requires the authorized roster and exact latest bytes",
          "[encounter-restart]") {
    auto source = accepted(EncounterAuthority::create(seats, {11}));
    const auto saved = accepted(source->stop());
    const auto rejected = [&](std::span<const unsigned char> bytes) {
        return std::holds_alternative<Error>(
            EncounterAuthority::restore(seats, {12}, {1}, saved.digest, bytes));
    };
    CHECK(rejected({}));
    CHECK(rejected(std::span{saved.bytes}.first(saved.bytes.size() - 1)));
    CHECK(rejected(std::array<unsigned char, saved.bytes.size() + 1>{}));
    auto damaged = saved.bytes;
    for (auto &byte : damaged) {
        byte ^= 1U;
        REQUIRE(rejected(damaged));
        byte ^= 1U;
    }
    CHECK(std::get<Error>(EncounterAuthority::restore(seats, {11}, {1}, saved.digest,
                                                      saved.bytes)) == Error::invalid);
    CHECK(std::get<Error>(EncounterAuthority::restore(seats, {12}, {2}, saved.digest,
                                                      saved.bytes)) == Error::stale);
    auto changed = seats;
    changed[1].vessel = 99;
    CHECK(std::get<Error>(EncounterAuthority::restore(changed, {12}, {1}, saved.digest,
                                                      saved.bytes)) == Error::invalid);
    changed[1].vessel = seats[0].vessel;
    CHECK(std::get<Error>(EncounterAuthority::create(changed, {12})) == Error::invalid);
    changed = seats;
    changed[1].identity = seats[0].identity;
    CHECK(std::get<Error>(EncounterAuthority::create(changed, {12})) == Error::invalid);
}

TEST_CASE("same admission numbers cannot revive combat or staged thrust", "[encounter-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto a = accepted(owner->grant(player));
    const auto b = accepted(owner->grant(rival));
    REQUIRE_FALSE(
        owner->submit(player, accepted(pilot::encode(pilot::Input{a.lease, {2}, 1, {1}}))));
    accepted(owner->act(player, a.lease, {1}, shot));
    const auto cut = accepted(owner->stop());
    CHECK(std::get<Error>(owner->step()) == Error::closed);
    CHECK(std::get<Error>(owner->stop()) == Error::closed);
    CHECK(std::get<Error>(owner->grant(player)) == Error::closed);
    const security::Action defend{security::Source::direct, Ship::player};
    CHECK(std::get<Error>(owner->act(rival, b.lease, {1}, defend)) == Error::closed);
    owner = accepted(EncounterAuthority::restore(seats, {12}, {1}, cut.digest, cut.bytes));
    const auto fresh = accepted(owner->grant(rival));
    const auto actor = accepted(owner->grant(player));
    CHECK(std::get<Error>(owner->act(rival, b.lease, {1}, defend)) == Error::stale);
    CHECK(std::get<Error>(owner->act(player, fresh.lease, {1}, defend)) == Error::stale);
    CHECK(std::get<Error>(owner->act(rival, fresh.lease, {2}, defend)) == Error::stale);
    CHECK(std::get<Error>(owner->act(player, actor.lease, {1}, shot)) == Error::order);
    CHECK(accepted(owner->act(rival, fresh.lease, {1}, defend)) == security::Verdict::defense);
    owner->revoke(rival);
    const auto update = accepted(owner->step());
    CHECK(update[0].receipt == std::nullopt);
    CHECK(update[1].snapshot == std::nullopt);
    CHECK(accepted(owner->grant(player)).position_metres == a.position_metres);
    CHECK(std::get<Error>(owner->act(rival, fresh.lease, {2}, defend)) == Error::stale);
    const auto mid = accepted(owner->stop());
    // The next listener can reuse the first admission number. Reusing its
    // authority as well would make the original lease current again.
    REQUIRE(std::holds_alternative<Error>(
        EncounterAuthority::restore(seats, {11}, {2}, mid.digest, mid.bytes)));
    owner = accepted(EncounterAuthority::restore(seats, {13}, {2}, mid.digest, mid.bytes));
    CHECK(owner->encounter().health().player.hull == 80);
    CHECK(owner->encounter().health().rival.hull == 80);
    CHECK(owner->encounter().health().bystander.hull == 100);
    accepted(owner->step());
    CHECK(owner->encounter().health().rival.hull == 80);
    CHECK(owner->encounter().health().bystander.hull == 80);
    CHECK(owner->encounter().crimes().size() == 2);
}

TEST_CASE("lost flight cannot strand the survivor at the native position limit",
          "[encounter-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto granted = accepted(owner->grant(player));
    pilot::Input thrust{granted.lease, {2}, 1, {1}};
    for (; thrust.tick.value <= 1101; ++thrust.tick.value, ++thrust.sequence) {
        const auto wire = std::get<pilot::InputWire>(pilot::encode(thrust));
        if (owner->submit(player, wire) || std::holds_alternative<Error>(owner->step()))
            FAIL("acceleration failed");
    }
    REQUIRE(accepted(owner->grant(player)).velocity_mps[0] > 99.99F);
    accepted(owner->act(player, granted.lease, {1101}, shot));
    while (owner->encounter().boundary().tick < Tick{1701})
        accepted(owner->step());
    REQUIRE(owner->encounter().health().player.hull == 0);
    const auto lost = accepted(owner->stop());
    owner = accepted(EncounterAuthority::restore(seats, {12}, {1701}, lost.digest, lost.bytes));
    accepted(owner->grant(rival));
    // At 100 m/s a drifting former ship would exceed 1,000 km by this point.
    while (owner->encounter().boundary().tick < Tick{602000}) {
        const auto step = owner->step();
        if (std::holds_alternative<Error>(step)) {
            CAPTURE(owner->encounter().boundary().tick.value);
            FAIL("lost ship closed the survivor's domain");
        }
    }
    const auto later = accepted(owner->stop());
    owner = accepted(EncounterAuthority::restore(seats, {13}, {602000}, later.digest, later.bytes));
    CHECK(std::get<Error>(owner->grant(player)) == Error::invalid);
    CHECK(accepted(owner->grant(rival)).tick == Tick{602000});
}

TEST_CASE("even an encounter without survivors binds both vessels and the completed tick",
          "[encounter-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const security::Action strike{security::Source::direct, Ship::bystander};
    for (const auto peer : {player, rival}) {
        const auto grant = accepted(owner->grant(peer));
        REQUIRE(accepted(owner->act(peer, grant.lease, {1}, strike)) == security::Verdict::crime);
    }
    while (owner->encounter().boundary().tick < Tick{602})
        accepted(owner->step());
    const auto saved = accepted(owner->stop());
    auto wrong = seats;
    wrong[0].vessel = 77;
    const auto restore = [&](EncounterAuthority::Seats roster, server::AuthorityInstance instance,
                             Tick tick) {
        return EncounterAuthority::restore(roster, instance, tick, saved.digest, saved.bytes);
    };
    CHECK(std::holds_alternative<Error>(restore(wrong, {12}, {602})));
    CHECK(std::holds_alternative<Error>(restore(seats, {11}, {602})));
    CHECK(std::holds_alternative<Error>(restore(seats, {12}, {603})));
    owner = accepted(restore(seats, {12}, {602}));
    for (const auto peer : {player, rival})
        CHECK(std::get<Error>(owner->grant(peer)) == Error::invalid);
    CHECK(owner->encounter().health().bystander.hull == 60);
    CHECK(owner->encounter().crimes().size() == 2);
}

TEST_CASE("encounter pilots approach and rebound in one frame without harm", "[contact-restart]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto a = accepted(owner->grant(player));
    const auto b = accepted(owner->grant(rival));
    REQUIRE(a.frame == b.frame);
    REQUIRE(a.position_metres[0] - b.position_metres[0] == 24.0);
    bool bounced = false;
    for (std::uint64_t n = 1; n <= 120; ++n) {
        const auto push = [&](net::Peer peer, pilot::Lease lease, float sign) {
            const pilot::Input input{lease, {n + 1}, n, {sign}};
            REQUIRE_FALSE(owner->submit(peer, accepted(pilot::encode(input))));
        };
        push(player, a.lease, -1);
        push(rival, b.lease, 1);
        accepted(owner->step());
        const auto right = accepted(owner->grant(player));
        const auto left = accepted(owner->grant(rival));
        REQUIRE(right.position_metres[0] - left.position_metres[0] > 4);
        if (right.velocity_mps[0] > 0 && left.velocity_mps[0] < 0) {
            bounced = true;
            break;
        }
    }
    CHECK(bounced);
    CHECK(owner->encounter().health() == combat::Snapshot{});
    CHECK(owner->encounter().crimes().empty());
}

TEST_CASE("a station push survives maintenance without changing either trajectory",
          "[contact-restart]") {
    const std::array wall{physics::Box{.position_metres = {9, 0, 0}, .dynamic = false}};
    const server::EncounterField field{{{{}, {5, 0, 0}}}, wall};
    auto baseline = accepted(EncounterAuthority::create(seats, {11}, field));
    auto owner = accepted(EncounterAuthority::create(seats, {12}, field));
    const auto push = [](EncounterAuthority &domain, std::uint64_t n) {
        const auto state = accepted(domain.grant(player));
        const pilot::Input input{state.lease, {n + 1}, n, {1}};
        REQUIRE_FALSE(domain.submit(player, accepted(pilot::encode(input))));
        accepted(domain.step());
    };
    const bool loss = GENERATE(false, true);
    CAPTURE(loss);
    const auto hit = [](EncounterAuthority &domain) {
        const auto pilot = accepted(domain.grant(rival));
        accepted(
            domain.act(rival, pilot.lease, pilot.tick, {security::Source::direct, Ship::player}));
    };
    for (std::uint64_t n = 1; n <= 240; ++n) {
        if (loss && n >= 237) {
            hit(*baseline);
            hit(*owner);
        }
        push(*baseline, n);
        push(*owner, n);
    }
    const auto id = accepted(owner->grant(player));
    const auto pushed = accepted(owner->grant(rival));
    REQUIRE(pushed.position_metres[0] > 5.8);
    REQUIRE(pushed.position_metres[0] < 6);
    REQUIRE(pushed.position_metres[0] - id.position_metres[0] > 4);
    REQUIRE(accepted(owner->contacts()) == EncounterAuthority::Contacts{true, {false, true}});
    if (loss) {
        hit(*baseline);
        hit(*owner);
        REQUIRE(accepted(owner->contacts()) == EncounterAuthority::Contacts{false, {false, true}});
    }
    const auto cut = accepted(owner->stop());
    REQUIRE(std::holds_alternative<Error>(
        EncounterAuthority::restore(seats, {13}, {241}, cut.digest, cut.bytes)));
    owner = accepted(EncounterAuthority::restore(seats, {13}, {241}, cut.digest, cut.bytes, field));
    for (std::uint64_t n = 241; n <= 361; ++n) {
        CAPTURE(n);
        REQUIRE(accepted(owner->contacts()) == accepted(baseline->contacts()));
        for (const auto peer : {rival, player}) {
            if (loss && peer == player) {
                REQUIRE(std::get<Error>(owner->grant(player)) == Error::invalid);
                continue;
            }
            const auto control = accepted(baseline->grant(peer));
            const auto restored = accepted(owner->grant(peer));
            REQUIRE(restored.frame != control.frame);
            REQUIRE(restored.tick == control.tick);
            REQUIRE(restored.position_metres == control.position_metres);
            REQUIRE(restored.rotation_xyzw == control.rotation_xyzw);
            REQUIRE(restored.velocity_mps == control.velocity_mps);
            REQUIRE(restored.angular_velocity_rps == control.angular_velocity_rps);
        }
        if (n == 361)
            break;
        if (loss) {
            accepted(baseline->step());
            accepted(owner->step());
        } else {
            push(*baseline, n);
            push(*owner, n);
        }
    }
    CHECK(owner->encounter().health() == baseline->encounter().health());
    CHECK(owner->encounter().crimes().size() == (loss ? 5 : 0));
}

TEST_CASE("restart is bound to the ordered static field and authored spawns", "[contact-restart]") {
    std::array<physics::Box, server::EncounterField::limit + 1> boxes{};
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        boxes[i].dynamic = false;
        boxes[i].position_metres[0] = 10 + 5 * static_cast<double>(i);
    }
    server::EncounterField field{.obstacles = boxes};
    REQUIRE(std::get<Error>(EncounterAuthority::create(seats, {1}, field)) == Error::capacity);
    field.obstacles = field.obstacles.first(server::EncounterField::limit);
    auto owner = accepted(EncounterAuthority::create(seats, {1}, field));
    const auto cut = accepted(owner->stop());
    const auto resume = [&] {
        return EncounterAuthority::restore(seats, {2}, {1}, cut.digest, cut.bytes, field);
    };
    owner = accepted(resume());
    std::swap(boxes[0], boxes[1]);
    CHECK(std::get<Error>(resume()) == Error::invalid);
    std::swap(boxes[0], boxes[1]);
    boxes[0].half_extent_metres[1] = 2;
    CHECK(std::get<Error>(resume()) == Error::invalid);
    boxes[0].half_extent_metres[1] = 1;
    field.starts[0][1] = 1;
    CHECK(std::get<Error>(resume()) == Error::invalid);
    field.starts[0] = field.starts[1];
    CHECK(std::get<Error>(EncounterAuthority::create(seats, {2}, field)) == Error::busy);
    field.starts[0] = boxes[0].position_metres;
    CHECK(std::get<Error>(EncounterAuthority::create(seats, {2}, field)) == Error::busy);
    field.starts[0] = {};
    boxes[0].dynamic = true;
    CHECK(std::get<Error>(EncounterAuthority::create(seats, {2}, field)) == Error::invalid);
}

namespace loop = test::loopback;
using Checkpoint = EncounterAuthority::Checkpoint;

TEST_CASE("launcher handoff refuses loss before the complete cut", "[publication]") {
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto cut = accepted(owner->stop());
    loop::Child source([&](int channel) {
        loop::check(loop::send_value(channel, cut.digest), "could not send digest");
        raise(SIGKILL);
    });
    const int status = source.wait_status(std::chrono::seconds{3});
    REQUIRE(WIFSIGNALED(status));
    REQUIRE(WTERMSIG(status) == SIGKILL);
    REQUIRE_THROWS_AS(loop::receive_handoff(source.channel), std::runtime_error);
}

TEST_CASE("launcher handoff requires the exact latest checkpoint", "[publication]") {
    auto quiet = accepted(EncounterAuthority::create(seats, {11}));
    const auto earlier = accepted(quiet->stop());
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto actor = accepted(owner->grant(player));
    accepted(owner->act(player, actor.lease, actor.tick, shot));
    const auto cut = accepted(owner->stop());
    const auto attempt = [&](const auto &bytes, bool valid) {
        loop::Child source([&](int channel) {
            loop::check(loop::send_value(channel, cut.digest) && loop::send_value(channel, bytes),
                        "could not send checkpoint");
        });
        source.join(std::chrono::seconds{3});
        if (!valid) {
            REQUIRE_THROWS_AS(loop::receive_handoff(source.channel), std::runtime_error);
            return;
        }
        const auto retained = loop::receive_handoff(source.channel);
        CHECK(retained.digest == cut.digest);
        CHECK(retained.bytes == cut.bytes);
    };
    std::array<unsigned char, Checkpoint{}.size() + 1> oversized{};
    std::ranges::copy(cut.bytes, oversized.begin());
    attempt(oversized, false);
    attempt(earlier.bytes, false);
    attempt(std::array<unsigned char, 1>{}, false);
    attempt(cut.bytes, true);
}

TEST_CASE("a short write never publishes part of the stopped encounter", "[publication]") {
    loop::CheckpointStore store;
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto actor = accepted(owner->grant(player));
    accepted(owner->act(player, actor.lease, actor.tick, shot));
    const auto cut = accepted(owner->stop());
    // Only the disposable writer has a file-size limit. The stopped owner
    // retains the original bytes, not a second simulation or a second stop.
    loop::Child writer([&](int) {
        const rlimit limit{cut.bytes.size() / 2, cut.bytes.size() / 2};
        loop::check(setrlimit(RLIMIT_FSIZE, &limit) == 0, "could not limit checkpoint write");
        try {
            loop::save(store.directory, cut.bytes);
        } catch (const loop::Unpublished &) {
            return;
        }
        throw std::runtime_error("short checkpoint write reported success");
    });
    writer.join(std::chrono::seconds{3});
    struct stat file = {};
    REQUIRE(fstatat(store.directory, "pilot", &file, AT_SYMLINK_NOFOLLOW) == -1);
    REQUIRE(errno == ENOENT);
    REQUIRE_THROWS_AS(loop::load<Checkpoint>(store.directory), std::runtime_error);
    loop::save(store.directory, cut.bytes);
    const auto bytes = loop::load<Checkpoint>(store.directory);
    REQUIRE(bytes == cut.bytes);
    auto resumed =
        accepted(EncounterAuthority::restore(seats, {12}, actor.tick, cut.digest, bytes));
    REQUIRE(resumed->encounter().crimes().size() == 1);
    accepted(resumed->step());
    CHECK(resumed->encounter().health().rival.hull == 80);
}

TEST_CASE("an interrupted writer cannot publish a synchronized staging file", "[publication]") {
    loop::CheckpointStore store;
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto cut = accepted(owner->stop());
    {
        loop::Child writer([&](int channel) {
            loop::save(store.directory, cut.bytes, [channel](int file) {
                if (fsync(file) == 0 && loop::send_value(channel, 's'))
                    pause();
                return -1;
            });
        });
        REQUIRE(loop::receive_value<char>(writer.channel) == 's');
        REQUIRE(kill(writer.process, SIGKILL) == 0);
        const int status = writer.wait_status(std::chrono::seconds{3});
        REQUIRE(WIFSIGNALED(status));
        REQUIRE(WTERMSIG(status) == SIGKILL);
    }
    REQUIRE_THROWS_AS(loop::load<Checkpoint>(store.directory), std::runtime_error);
    // A retry must rebuild from the retained cut, not promote the orphan.
    const int orphan =
        openat(store.directory, ".pilot.pending", O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
    REQUIRE(orphan >= 0);
    REQUIRE(close(orphan) == 0);
    loop::save(store.directory, cut.bytes);
    CHECK(loop::load<Checkpoint>(store.directory) == cut.bytes);
    struct stat entry = {};
    REQUIRE(fstatat(store.directory, ".pilot.pending", &entry, AT_SYMLINK_NOFOLLOW) == -1);
    REQUIRE(errno == ENOENT);
}

TEST_CASE("an uncertain publication can only confirm the exact retained cut", "[publication]") {
    loop::CheckpointStore store;
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    auto earlier = accepted(EncounterAuthority::create(seats, {11}));
    const auto quiet = accepted(earlier->stop());
    const auto actor = accepted(owner->grant(player));
    accepted(owner->act(player, actor.lease, actor.tick, shot));
    const auto cut = accepted(owner->stop());
    // Linux O_PATH permits relative opens and rename but not directory fsync.
    const int path = openat(store.directory, ".", O_PATH | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(path >= 0);
    CHECK_THROWS_AS(loop::save(path, cut.bytes), loop::Unconfirmed);
    CHECK(loop::load<Checkpoint>(store.directory) == cut.bytes);
    CHECK_THROWS_AS(loop::save(path, cut.bytes), loop::Unconfirmed);
    REQUIRE(close(path) == 0);
    CHECK_THROWS_AS(loop::save(store.directory, quiet.bytes), std::runtime_error);
    REQUIRE(loop::load<Checkpoint>(store.directory) == cut.bytes);
    loop::save(store.directory, cut.bytes);
    CHECK(loop::load<Checkpoint>(store.directory) == cut.bytes);
}

TEST_CASE("publication refuses an unsafe or damaged destination instead of replacing it",
          "[publication]") {
    loop::CheckpointStore store;
    auto owner = accepted(EncounterAuthority::create(seats, {11}));
    const auto cut = accepted(owner->stop());
    const int directory = store.directory;
    loop::save(directory, cut.bytes);
    SECTION("truncated file") {
        const int file = openat(directory, "pilot", O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
        REQUIRE(file >= 0);
        REQUIRE(close(file) == 0);
    }
    SECTION("additional hard link") {
        REQUIRE(linkat(directory, "pilot", directory, ".pilot.pending", 0) == 0);
    }
    SECTION("symlink to the exact bytes") {
        REQUIRE(renameat(directory, "pilot", directory, ".pilot.pending") == 0);
        REQUIRE(symlinkat(".pilot.pending", directory, "pilot") == 0);
    }
    REQUIRE_THROWS_AS(loop::load<Checkpoint>(directory), std::runtime_error);
    REQUIRE_THROWS_AS(loop::save(directory, cut.bytes), std::runtime_error);
    REQUIRE_THROWS_AS(loop::load<Checkpoint>(directory), std::runtime_error);
}
} // namespace
