#include "security/encounter.hpp"
#include <bit>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace ngen;
using namespace ngen::security;
using combat::Ship;

template <class T> T accepted(Result<T> result) {
    REQUIRE(std::holds_alternative<T>(result));
    return std::get<T>(result);
}

struct Pair {
    Encounter game;
    Control player = accepted(game.connect(Ship::player));
    Control rival = accepted(game.connect(Ship::rival));
};
} // namespace

TEST_CASE_METHOD(Pair, "A drone order dispatches immediately and harms once on the next tick") {
    const auto order = game.boundary();
    const Action drone{Source::drone, Ship::rival};
    REQUIRE(accepted(game.act(player, order, drone)) == Verdict::crime);
    CHECK(game.health().rival.hull == 100);
    CHECK(game.response(Ship::player) == Response{order.tick});
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front() == Crime{order, 1, Ship::player, Ship::rival, 1});
    CHECK(game.act(player, order, drone) == Result<Verdict>{Error::order});
    REQUIRE(game.disconnect(player));
    accepted(game.advance({20}));
    CHECK(game.health().rival.hull == 80);
    REQUIRE(game.traces().size() == 1);
    CHECK(game.traces().front().primary == Tick{2});
    CHECK(game.traces().front().actor == Ship::player);
    CHECK(game.traces().front().action.source == Source::drone);
    accepted(game.advance({601}));
    CHECK(game.health().rival.hull == 80);
    CHECK(game.health().player.hull == 0);
}

TEST_CASE_METHOD(Pair, "A drone handoff changes future control, not blame or the harm clock") {
    const Action attack{Source::drone, Ship::rival};
    const auto first = accepted(game.permit(true));
    CHECK(game.act(rival, first, {Source::drone, Ship::player}) == Result<Verdict>{Error::invalid});
    REQUIRE(accepted(game.act(player, first, attack)) == Verdict::permitted);
    const auto changed = accepted(game.assign_drone(Ship::rival));
    CHECK(changed.rules != first.rules);
    CHECK(game.act(rival, first, {Source::drone, Ship::player}) == Result<Verdict>{Error::stale});
    accepted(game.end());
    const auto hit = accepted(game.advance({2}));
    CHECK(game.health().rival.hull == 80);
    CHECK(game.act(player, hit, attack) == Result<Verdict>{Error::invalid});
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.response(Ship::rival));
    REQUIRE(game.traces().size() == 1);
    CHECK(game.traces().front().verdict == Verdict::permitted);
    CHECK(game.cross(player, accepted(game.advance({3601})), 2) == Result<Boundary>{Error::busy});
    CHECK(game.advance({3601}) == Result<Boundary>{Error::order});
    accepted(game.cross(player, accepted(game.advance({3602})), 2));
}

TEST_CASE_METHOD(Pair, "Allowed splash still harms a bystander and dispatches against its author") {
    const auto third = accepted(game.connect(Ship::bystander));
    const auto start = accepted(game.permit(true));
    const Action attack{Source::drone, Ship::rival, Spread::splash};
    REQUIRE(accepted(game.act(player, start, attack)) == Verdict::permitted);
    CHECK(game.crimes().empty());
    CHECK(game.transfer_hold(Ship::player) == Error::busy);
    accepted(game.assign_drone(Ship::bystander));
    accepted(game.end());
    const auto hit = accepted(game.advance({2}));
    CHECK(game.health().rival.hull == 80);
    CHECK(game.health().bystander.hull == 80);
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front() == Crime{hit, 1, Ship::player, Ship::bystander, 1});
    CHECK(game.response(Ship::player) == Response{hit.tick});
    CHECK_FALSE(game.response(Ship::rival));
    CHECK_FALSE(game.response(Ship::bystander));
    REQUIRE(game.traces().size() == 1);
    const auto &cause = game.traces().front();
    CHECK(cause.when == start);
    CHECK(cause.primary == hit.tick);
    CHECK(cause.secondary == hit.tick);
    CHECK(cause.collateral == Ship::bystander);
    CHECK(cause.collateral_verdict == Verdict::crime);
    SECTION("the third pilot can defend against the original actor") {
        CHECK(accepted(game.act(third, hit, {Source::drone, Ship::player})) == Verdict::defense);
        accepted(game.advance({3}));
        CHECK(game.health().player.hull == 80);
    }
    SECTION("the third pilot can respond directly without using the drone") {
        CHECK(game.act(third, hit, {Source::direct, Ship::player}) ==
              Result<Verdict>{Verdict::defense});
        CHECK(game.health().player.hull == 80);
        CHECK(game.health().rival.hull == 80);
        CHECK_FALSE(game.response(Ship::bystander));
    }
    SECTION("the third pilot cannot retaliate against the original target") {
        CHECK(accepted(game.act(third, hit, {Source::drone, Ship::rival})) == Verdict::crime);
    }
    SECTION("the third pilot can flee immediately") { accepted(game.cross(third, hit, 2)); }
}

TEST_CASE_METHOD(Pair,
                 "A secondary explosion inherits its cause, never the damaged ship's identity") {
    const auto third = accepted(game.connect(Ship::bystander));
    const Action chain{Source::projectile, Ship::player, Spread::chain};
    const auto start = game.boundary();
    accepted(game.strike(player, start));
    REQUIRE(game.act(rival, start, chain) == Result<Verdict>{Verdict::defense});
    accepted(game.end());
    SECTION("the owner can skip over both stages and police deadlines") {
        REQUIRE(game.disconnect(rival));
        accepted(game.advance({900}));
        REQUIRE(game.traces().size() == 1);
        CHECK(game.traces().front().primary == Tick{2});
        CHECK(game.traces().front().secondary == Tick{3});
        CHECK(game.traces().front().verdict == Verdict::defense);
        CHECK(game.health().bystander.hull == 80);
        REQUIRE(game.crimes().size() == 2);
        const auto &collateral = game.crimes().back();
        CHECK(collateral.when.tick == Tick{3});
        CHECK(collateral.actor == Ship::rival);
        CHECK(collateral.victim == Ship::bystander);
        CHECK(collateral.cause == 1);
        CHECK(game.response(Ship::rival) == Response{Tick{3}, Tick{303}, Tick{543}});
        CHECK(game.response(Ship::player) == Response{Tick{1}, Tick{301}, Tick{541}});
        CHECK_FALSE(game.response(Ship::bystander));
    }
    SECTION("leaving and returning does not put a pilot back into a pending effect") {
        accepted(game.cross(third, game.boundary(), 2));
        accepted(game.cross(third, accepted(game.advance({2})), 1));
        accepted(game.advance({3}));
        CHECK(game.health().player.hull == 80);
        CHECK(game.health().bystander.hull == 100);
        CHECK(game.crimes().size() == 1);
        CHECK_FALSE(game.transfer_hold(Ship::rival));
        CHECK(game.cross(rival, accepted(game.advance({3601})), 2) ==
              Result<Boundary>{Error::busy});
        accepted(game.cross(rival, accepted(game.advance({3602})), 2));
    }
}

TEST_CASE_METHOD(Pair, "Hostile tractor use is aggression but forced contacts are not damage") {
    const auto third = accepted(game.connect(Ship::bystander));
    const auto at = game.boundary();
    CHECK(game.act(player, at, {Source::tractor, Ship::rival, Spread::chain}) ==
          Result<Verdict>{Error::invalid});
    REQUIRE(game.act(player, at, {Source::tractor, Ship::rival}) ==
            Result<Verdict>{Verdict::crime});
    const auto after = accepted(game.advance({180}));
    CHECK(game.health() == combat::Snapshot{});
    REQUIRE(game.traces().size() == 1);
    CHECK(game.traces().front().primary == Tick{});
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front() == Crime{at, 1, Ship::player, Ship::rival, 1});
    CHECK(game.response(Ship::player) == Response{at.tick});
    CHECK_FALSE(game.response(Ship::rival));
    accepted(game.cross(rival, after, 2));
    accepted(game.cross(third, game.boundary(), 2));
}

TEST_CASE_METHOD(Pair, "Lawless secondary harm refreshes only the original pilot's clock") {
    const auto third = accepted(game.connect(Ship::bystander));
    for (auto control : {player, rival, third})
        accepted(game.cross(control, game.boundary(), 2));
    const auto at = accepted(game.advance({2}));
    const Action chain{Source::projectile, Ship::rival, Spread::chain};
    CHECK(accepted(game.act(player, at, chain)) == Verdict::lawless);
    const auto impact = accepted(game.advance({3}));
    CHECK(game.health().rival.hull == 80);
    CHECK(game.health().bystander.hull == 100);
    accepted(game.cross(rival, impact, 1));
    const auto secondary = accepted(game.advance({4}));
    CHECK(game.health().bystander.hull == 80);
    accepted(game.cross(third, secondary, 1));
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.response(Ship::player));
    CHECK(game.cross(player, accepted(game.advance({3603})), 1) == Result<Boundary>{Error::busy});
    accepted(game.cross(player, accepted(game.advance({3604})), 1));
}

TEST_CASE_METHOD(Pair, "A missed primary cannot cause secondary harm or extend the action clock") {
    const auto at = accepted(game.permit(true));
    accepted(game.act(player, at, {Source::drone, Ship::rival, Spread::chain}));
    accepted(game.cross(rival, at, 2));
    const auto early = accepted(game.advance({3600}));
    CHECK(game.health() == combat::Snapshot{});
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.transfer_hold(Ship::player));
    CHECK(game.cross(player, early, 2) == Result<Boundary>{Error::busy});
    accepted(game.cross(player, accepted(game.advance({3601})), 2));
}

TEST_CASE_METHOD(Pair, "Reservations prevent a later action consuming the last collateral slot") {
    const auto third = accepted(game.connect(Ship::bystander));
    for (std::uint64_t t = 1; t <= 7; ++t) {
        if (t > 1)
            accepted(game.advance({t}));
        accepted(game.end());
        CHECK(accepted(game.strike(t % 2 ? player : rival, game.boundary())) == Verdict::crime);
    }
    const Action blast{Source::projectile, Ship::rival, Spread::splash};
    const auto at = accepted(game.advance({8}));
    CHECK(game.act(player, at, blast) == Result<Verdict>{Error::capacity});
    CHECK(game.traces().empty());
    const auto grant = accepted(game.permit(true));
    REQUIRE(game.act(player, grant, blast) == Result<Verdict>{Verdict::permitted});
    CHECK(game.act(third, grant, {Source::direct, Ship::player}) ==
          Result<Verdict>{Error::capacity});
    CHECK(game.health().player.hull == 40);
    accepted(game.advance({9}));
    REQUIRE(game.crimes().size() == 8);
    CHECK(game.crimes().back().victim == Ship::bystander);
    CHECK(game.health().bystander.hull == 80);
    CHECK(game.health().rival.hull == 0);
    CHECK(game.response(Ship::rival) == Response{Tick{2}, {}, Tick{9}});
    CHECK(game.response(Ship::player) == Response{Tick{1}});
}

TEST_CASE_METHOD(Pair, "Indirect admission is bounded and refuses malformed or impossible work") {
    const auto at = accepted(game.permit(true));
    const Action chain{Source::drone, Ship::rival, Spread::chain};
    CHECK(game.act({}, at, chain) == Result<Verdict>{Error::stale});
    CHECK(game.act(player, at, {std::bit_cast<Source>(std::uint8_t{99}), Ship::rival}) ==
          Result<Verdict>{Error::invalid});
    CHECK(game.act(player, at, {Source::projectile, Ship::none}) ==
          Result<Verdict>{Error::invalid});
    CHECK(game.act(player, at, {Source::drone, Ship::player}) == Result<Verdict>{Error::invalid});
    CHECK(game.assign_drone(Ship::none) == Result<Boundary>{Error::invalid});
    SECTION("even uncharged actions cannot overwrite causal history") {
        const Action pull{Source::tractor, Ship::rival};
        for (std::uint64_t tick = 1; tick <= 8; ++tick) {
            if (tick > 1)
                accepted(game.advance({tick}));
            accepted(game.act(player, game.boundary(), pull));
        }
        REQUIRE(game.traces().size() == 8);
        CHECK(game.act(player, accepted(game.advance({9})), pull) ==
              Result<Verdict>{Error::capacity});
        CHECK(game.traces().front().when == at);
        accepted(game.cross(player, accepted(game.advance({3608})), 2));
    }
    SECTION("the last possible collateral dispatch must have a representable deadline") {
        const auto late = accepted(game.advance({UINT64_MAX - 601}));
        CHECK(game.act(player, late, chain) == Result<Verdict>{Error::overflow});
        CHECK(game.traces().empty());
        CHECK(game.crimes().empty());
        accepted(game.cross(player, late, 2));
    }
}

TEST_CASE_METHOD(Pair, "An unrelated departure cannot end the combatants' defense or grant") {
    const auto third = accepted(game.connect(Ship::bystander));
    SECTION("defense") {
        accepted(game.strike(player, game.boundary()));
        const auto after = accepted(game.cross(third, game.boundary(), 2));
        CHECK(accepted(game.strike(rival, after)) == Verdict::defense);
    }
    SECTION("permission") {
        const auto after = accepted(game.cross(third, accepted(game.permit(true)), 2));
        CHECK(accepted(game.strike(player, after)) == Verdict::permitted);
    }
}

TEST_CASE_METHOD(Pair, "An unprovoked first strike inflicts damage and opens a protected case") {
    const auto when = game.boundary();
    const auto result = accepted(game.strike(player, when));
    CHECK(result == Verdict::crime);
    CHECK(game.health().rival.hull == 80);
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front() == Crime{when, 1, Ship::player, Ship::rival});
}

TEST_CASE_METHOD(Pair, "The first crime dispatches one response without postponement") {
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    REQUIRE(game.response(Ship::player) == Response{first.tick});
    CHECK_FALSE(game.response(Ship::rival));
    accepted(game.strike(player, accepted(game.advance({300}))));
    CHECK(game.response(Ship::player) == Response{first.tick});
    CHECK(game.crimes().size() == 2);
}

TEST_CASE_METHOD(Pair, "Police arrive in five seconds and resolve the case by ten") {
    const auto start = accepted(game.advance({121}));
    accepted(game.strike(player, start));
    accepted(game.advance({420}));
    CHECK(game.response(Ship::player) == Response{start.tick});
    accepted(game.advance({421}));
    CHECK(game.response(Ship::player) == Response{start.tick, Tick{421}});
    CHECK(game.health().player.hull == 100);
    accepted(game.advance({720}));
    CHECK(game.health().player.hull == 20);
    accepted(game.advance({721}));
    CHECK(game.health().player.hull == 0);
    CHECK(game.health().rival.hull == 80);
    CHECK(game.response(Ship::player) == Response{start.tick, Tick{421}, Tick{721}});
    CHECK(game.crimes().size() == 1);
}

TEST_CASE_METHOD(Pair, "Defender-caused loss ends the response without a second loss") {
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    for (std::uint64_t tick = 2; tick <= 6; ++tick)
        CHECK(accepted(game.strike(rival, accepted(game.advance({tick})))) == Verdict::defense);
    CHECK(game.health().player.hull == 0);
    const Response closed{first.tick, {}, Tick{6}};
    CHECK(game.response(Ship::player) == closed);
    accepted(game.advance({5000}));
    CHECK(game.response(Ship::player) == closed);
    CHECK_FALSE(game.response(Ship::rival));
    CHECK(game.health().rival.hull == 80);
    CHECK(game.crimes().size() == 1);
}

TEST_CASE_METHOD(Pair, "Disconnect retires input but the offending ship remains in simulation") {
    accepted(game.strike(player, game.boundary()));
    REQUIRE(game.disconnect(player));
    CHECK_FALSE(game.disconnect(player));
    const auto next = accepted(game.advance({2}));
    CHECK(game.strike(player, next) == Result<Verdict>{Error::stale});
    accepted(game.advance({361}));
    CHECK(game.health().player.hull == 80);
    const auto replacement = accepted(game.connect(Ship::player));
    CHECK(game.cross(replacement, game.boundary(), 2) == Result<Boundary>{Error::busy});
    REQUIRE(game.disconnect(replacement));
    accepted(game.advance({601}));
    CHECK(game.health().player.hull == 0);
    const auto returned = accepted(game.connect(Ship::player));
    CHECK(game.strike(returned, game.boundary()) == Result<Verdict>{Error::invalid});
    CHECK(game.response(Ship::player) == Response{Tick{1}, Tick{301}, Tick{601}});
}

TEST_CASE_METHOD(Pair, "The owner must hold transfer of a wanted or lost ship") {
    CHECK_FALSE(game.transfer_hold(Ship::player));
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    accepted(game.strike(rival, first));
    CHECK(game.transfer_hold(Ship::player) == Error::busy);
    CHECK_FALSE(game.transfer_hold(Ship::rival));
    accepted(game.end());
    CHECK(game.transfer_hold(Ship::player) == Error::busy);
    accepted(game.advance({3601}));
    CHECK(game.transfer_hold(Ship::player) == Error::invalid);
    CHECK_FALSE(game.transfer_hold(Ship::rival));
    CHECK(game.transfer_hold(Ship::none) == Error::invalid);
}

TEST_CASE_METHOD(Pair, "Reconnecting replaces control but preserves the victim's defense") {
    const auto when = game.boundary();
    accepted(game.strike(player, when));
    const auto replacement = accepted(game.connect(Ship::rival));
    CHECK(game.strike(rival, when) == Result<Verdict>{Error::stale});
    CHECK(accepted(game.strike(replacement, when)) == Verdict::defense);
    CHECK(game.health().player.hull == 80);
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front().actor == Ship::player);
}

TEST_CASE_METHOD(Pair, "An unresisting victim can flee without cancelling the police response") {
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    accepted(game.cross(rival, first, 2));
    const auto rejoined = accepted(game.connect(Ship::player));
    const auto early = accepted(game.advance({first.tick.value + 599}));
    CHECK(game.cross(rejoined, early, 2) == Result<Boundary>{Error::busy});
    CHECK(game.strike(rejoined, early) == Result<Verdict>{Error::invalid});
    const auto later = accepted(game.advance({first.tick.value + 3600}));
    CHECK(game.cross(rejoined, later, 2) == Result<Boundary>{Error::invalid});
    CHECK(game.response(Ship::player) == Response{first.tick, Tick{301}, Tick{601}});
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front().when == first);
}

TEST_CASE_METHOD(Pair, "Lawful retaliation refreshes only the responding pilot's travel lock") {
    accepted(game.strike(player, game.boundary()));
    CHECK(accepted(game.strike(rival, accepted(game.advance({2})))) == Verdict::defense);
    CHECK(accepted(game.strike(rival, accepted(game.advance({300})))) == Verdict::defense);
    const auto early = accepted(game.advance({3899}));
    CHECK(game.cross(rival, early, 2) == Result<Boundary>{Error::busy});
    CHECK_FALSE(game.response(Ship::rival));
    CHECK(game.health().rival.hull == 80);
    accepted(game.cross(rival, accepted(game.advance({3900})), 2));
    CHECK(game.crimes().size() == 1);
}

TEST_CASE_METHOD(Pair, "Lawless aggression blocks return travel without a police case") {
    const auto left = accepted(game.cross(player, game.boundary(), 2));
    accepted(game.cross(rival, left, 2));
    const auto there = accepted(game.advance({2}));
    CHECK(accepted(game.strike(rival, there)) == Verdict::lawless);
    CHECK(game.health().player.hull == 80);
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.response(Ship::rival));
    accepted(game.cross(player, there, 1));
    CHECK(game.cross(rival, accepted(game.advance({3601})), 1) == Result<Boundary>{Error::busy});
    accepted(game.cross(rival, accepted(game.advance({3602})), 1));
}

TEST_CASE_METHOD(Pair, "Ending the encounter clears defense, not the case or the travel lock") {
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    SECTION("departure and return") {
        accepted(game.cross(rival, first, 2));
        accepted(game.cross(rival, accepted(game.advance({2})), 1));
    }
    SECTION("the owner ends the encounter in the same system") { accepted(game.end()); }
    const auto again = accepted(game.advance({3}));
    CHECK(game.cross(player, again, 2) == Result<Boundary>{Error::busy});
    CHECK(accepted(game.strike(rival, again)) == Verdict::crime);
    REQUIRE(game.crimes().size() == 2);
    CHECK(game.crimes().front().when == first);
    CHECK(game.crimes().back().when.encounter != first.encounter);
}

TEST_CASE_METHOD(Pair, "Only a current server grant makes the pair's combat explicitly legal") {
    const auto before = game.boundary();
    const auto legal = accepted(game.permit(true));
    CHECK(legal.rules != before.rules);
    CHECK(game.strike(player, before) == Result<Verdict>{Error::stale});
    CHECK(accepted(game.strike(player, legal)) == Verdict::permitted);
    CHECK(game.health().rival.hull == 80);
    CHECK(game.crimes().empty());
    CHECK(game.cross(player, accepted(game.advance({3600})), 2) == Result<Boundary>{Error::busy});
    const auto old = game.boundary();
    SECTION("the grant is revoked") { accepted(game.permit(false)); }
    SECTION("a grant cannot follow the pair into another encounter") { accepted(game.end()); }
    CHECK(game.strike(rival, old) == Result<Verdict>{Error::stale});
    CHECK(accepted(game.strike(rival, game.boundary())) == Verdict::crime);
    accepted(game.cross(player, accepted(game.advance({3601})), 2));
}

TEST_CASE_METHOD(Pair, "A pilot cannot spend a tick twice or spoof state to evade the timer") {
    const auto first = game.boundary();
    CHECK(game.connect(Ship::none) == Result<Control>{Error::invalid});
    CHECK(game.strike({}, first) == Result<Verdict>{Error::stale});
    CHECK(game.cross(player, first, 99) == Result<Boundary>{Error::invalid});
    CHECK(game.boundary() == first);
    accepted(game.strike(player, first));
    player = accepted(game.connect(Ship::player));
    CHECK(game.strike(player, first) == Result<Verdict>{Error::order});
    CHECK(game.cross(player, first, 2) == Result<Boundary>{Error::busy});
    const auto next = accepted(game.advance({2}));
    CHECK(game.advance({1}) == Result<Boundary>{Error::order});
    auto future = next;
    future.tick = {3601};
    CHECK(game.cross(player, future, 2) == Result<Boundary>{Error::stale});
    CHECK(game.strike(player, first) == Result<Verdict>{Error::stale});
    CHECK(game.health().rival.hull == 80);
    CHECK(game.crimes().size() == 1);
    const auto left = accepted(game.cross(rival, next, 2));
    CHECK(game.cross(rival, left, 1) == Result<Boundary>{Error::order});
}

TEST_CASE_METHOD(Pair, "Losing the victim before arrival does not cancel the original response") {
    for (std::uint64_t tick = 1; tick <= 5; ++tick) {
        if (tick > 1)
            accepted(game.advance({tick}));
        CHECK(accepted(game.strike(player, game.boundary())) == Verdict::crime);
    }
    CHECK(game.health().rival.hull == 0);
    CHECK(game.crimes().size() == 5);
    accepted(game.advance({601}));
    CHECK(game.health().player.hull == 0);
    CHECK(game.response(Ship::player) == Response{Tick{1}, Tick{301}, Tick{601}});
    CHECK_FALSE(game.response(Ship::rival));
}

TEST_CASE_METHOD(Pair, "A loss prevents escape and rejected strikes do not refresh travel locks") {
    accepted(game.permit(true));
    for (std::uint64_t tick = 1; tick <= 5; ++tick) {
        if (tick > 1)
            accepted(game.advance({tick}));
        CHECK(accepted(game.strike(player, game.boundary())) == Verdict::permitted);
    }
    CHECK(game.health().rival.hull == 0);
    CHECK(game.cross(rival, game.boundary(), 2) == Result<Boundary>{Error::invalid});
    const auto early = accepted(game.advance({3604}));
    CHECK(game.strike(player, early) == Result<Verdict>{Error::invalid});
    CHECK(game.cross(player, early, 2) == Result<Boundary>{Error::busy});
    accepted(game.cross(player, accepted(game.advance({3605})), 2));
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.response(Ship::player));
}

TEST_CASE_METHOD(Pair, "Full case storage refuses before damage and pending work still drains") {
    const auto first = game.boundary();
    for (std::uint64_t tick = 1; tick <= 8; ++tick) {
        if (tick > 1) {
            accepted(game.advance({tick}));
            accepted(game.end());
        }
        const auto actor = tick % 2 ? player : rival;
        CHECK(accepted(game.strike(actor, game.boundary())) == Verdict::crime);
    }
    accepted(game.end());
    const auto ready = accepted(game.advance({9}));
    CHECK(game.strike(player, ready) == Result<Verdict>{Error::capacity});
    REQUIRE(game.crimes().size() == 8);
    CHECK(game.crimes().front().when == first);
    CHECK(game.health().rival.hull == 20);
    CHECK(game.response(Ship::player) == Response{Tick{1}});
    CHECK(game.response(Ship::rival) == Response{Tick{2}});
    accepted(game.advance({3607}));
    CHECK(game.response(Ship::player) == Response{Tick{1}, Tick{301}, Tick{361}});
    CHECK(game.response(Ship::rival) == Response{Tick{2}, Tick{302}, Tick{362}});
}

TEST_CASE_METHOD(Pair, "Refuse a new crime if the response cannot finish before tick exhaustion") {
    const auto late = accepted(game.advance({UINT64_MAX - 599}));
    CHECK(game.strike(player, late) == Result<Verdict>{Error::overflow});
    CHECK(game.health().rival.hull == 100);
    CHECK(game.crimes().empty());
    CHECK_FALSE(game.response(Ship::player));
    accepted(game.cross(player, late, 2));
}

TEST_CASE_METHOD(Pair, "The last representable police deadline still resolves exactly once") {
    const auto at = accepted(game.advance({UINT64_MAX - 600}));
    accepted(game.strike(rival, at));
    accepted(game.advance({UINT64_MAX}));
    CHECK(game.health().rival.hull == 0);
    CHECK(game.response(Ship::rival) ==
          Response{at.tick, Tick{UINT64_MAX - 300}, Tick{UINT64_MAX}});
}

TEST_CASE_METHOD(Pair, "A late aggression cannot wrap its deadline into the past") {
    accepted(game.permit(true));
    accepted(game.strike(player, accepted(game.advance({UINT64_MAX - 1}))));
    const auto last = accepted(game.advance({UINT64_MAX}));
    CHECK(game.cross(player, last, 2) == Result<Boundary>{Error::busy});
    CHECK(game.advance({0}) == Result<Boundary>{Error::order});
}
