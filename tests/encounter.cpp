#include "security/encounter.hpp"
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

TEST_CASE_METHOD(Pair, "An unprovoked first strike inflicts damage and opens a protected case") {
    const auto when = game.boundary();
    const auto result = accepted(game.strike(player, when));
    CHECK(result == Verdict::crime);
    CHECK(game.health().rival.hull == 80);
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front() == Crime{when, 1, Ship::player, Ship::rival});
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

TEST_CASE_METHOD(Pair, "An unresisting victim can flee but the aggressor must wait 3600 ticks") {
    const auto first = game.boundary();
    accepted(game.strike(player, first));
    accepted(game.cross(rival, first, 2));
    const auto rejoined = accepted(game.connect(Ship::player));
    const auto early = accepted(game.advance({first.tick.value + 3599}));
    CHECK(game.cross(rejoined, early, 2) == Result<Boundary>{Error::busy});
    CHECK(game.strike(rejoined, early) == Result<Verdict>{Error::invalid});
    const auto ready = accepted(game.advance({first.tick.value + 3600}));
    accepted(game.cross(rejoined, ready, 2));
    REQUIRE(game.crimes().size() == 1);
    CHECK(game.crimes().front().when == first);
}

TEST_CASE_METHOD(Pair, "Lawful retaliation refreshes only the responding pilot's travel lock") {
    accepted(game.strike(player, game.boundary()));
    CHECK(accepted(game.strike(rival, accepted(game.advance({2})))) == Verdict::defense);
    CHECK(accepted(game.strike(rival, accepted(game.advance({3600})))) == Verdict::defense);
    const auto early = accepted(game.advance({3601}));
    CHECK(game.cross(rival, early, 2) == Result<Boundary>{Error::busy});
    accepted(game.cross(player, early, 2));
    CHECK(game.cross(rival, accepted(game.advance({7199})), 2) == Result<Boundary>{Error::busy});
    accepted(game.cross(rival, accepted(game.advance({7200})), 2));
    CHECK(game.crimes().size() == 1);
}

TEST_CASE_METHOD(Pair, "Lawless aggression blocks return travel without a police case") {
    const auto left = accepted(game.cross(player, game.boundary(), 2));
    accepted(game.cross(rival, left, 2));
    const auto there = accepted(game.advance({2}));
    CHECK(accepted(game.strike(rival, there)) == Verdict::lawless);
    CHECK(game.health().player.hull == 80);
    CHECK(game.crimes().empty());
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

TEST_CASE_METHOD(Pair, "A loss prevents escape and rejected strikes do not refresh travel locks") {
    for (std::uint64_t tick = 1; tick <= 5; ++tick) {
        if (tick > 1)
            accepted(game.advance({tick}));
        CHECK(accepted(game.strike(player, game.boundary())) == Verdict::crime);
    }
    CHECK(game.health().rival.hull == 0);
    CHECK(game.cross(rival, game.boundary(), 2) == Result<Boundary>{Error::invalid});
    const auto early = accepted(game.advance({3604}));
    CHECK(game.strike(player, early) == Result<Verdict>{Error::invalid});
    CHECK(game.cross(player, early, 2) == Result<Boundary>{Error::busy});
    accepted(game.cross(player, accepted(game.advance({3605})), 2));
    CHECK(game.crimes().size() == 5);
}

TEST_CASE_METHOD(Pair, "Full case storage rejects before damage, eviction or a new lock") {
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
    const auto ready = accepted(game.advance({3607}));
    CHECK(game.strike(player, ready) == Result<Verdict>{Error::capacity});
    REQUIRE(game.crimes().size() == 8);
    CHECK(game.crimes().front().when == first);
    CHECK(game.health().rival.hull == 20);
    accepted(game.cross(player, ready, 2));
}

TEST_CASE_METHOD(Pair, "A late aggression cannot wrap its deadline into the past") {
    accepted(game.strike(player, accepted(game.advance({UINT64_MAX - 1}))));
    const auto last = accepted(game.advance({UINT64_MAX}));
    CHECK(game.cross(player, last, 2) == Result<Boundary>{Error::busy});
    CHECK(game.advance({0}) == Result<Boundary>{Error::order});
}
