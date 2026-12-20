#include "server/encounter_authority.hpp"
#include <catch2/catch_test_macros.hpp>
#include <stdexcept>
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
} // namespace
