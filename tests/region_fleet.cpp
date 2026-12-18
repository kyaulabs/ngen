#include "fleet/scenario.hpp"
#include "fleet/schedule.hpp"
#include "fleet/soak.hpp"
#include "fleet/support.hpp"
#include "security/encounter.hpp"
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <iostream>
#include <sstream>

namespace {
using namespace ngen;
using namespace ngen::fleet;
using namespace ngen::region;
using namespace std::chrono_literals;

TEST_CASE("repair and admission follow destination seconds, not elapsed wall time",
          "[region][support]") {
    for (const auto rate : {Scale::full, Scale::half, Scale::quarter}) {
        Clock clock(rate);
        Destination port;
        for (auto now = 1ms; now <= 4s; now += 1ms) {
            if (!std::get<bool>(clock.begin(now)))
                continue;
            const auto stamp = std::get<Time>(clock.finish(now));
            const auto tick = stamp.flight.value;
            const auto offer = tick <= 120 ? Arrival::reinforcement : Arrival::supply;
            const auto refused = port.advance(stamp, offer);
            if (tick % 60 != 0)
                REQUIRE(refused == Error::busy);
            else
                REQUIRE(refused == std::nullopt);
        }
        const auto expected = rate == Scale::full   ? Support{84, 2, 2}
                              : rate == Scale::half ? Support{82, 2, 0}
                                                    : Support{81, 1, 0};
        CHECK(port.state() == expected);
    }
}

TEST_CASE("neither repeated nor missed boundaries accumulate repair or support credit",
          "[region][gate]") {
    Destination port;
    CHECK(port.advance({{60}}, Arrival::supply) == Error::order);
    for (unsigned tick = 2; tick <= 1260; tick += 2) {
        const Time stamp{{tick}, Scale::quarter};
        const auto offer = tick == 120   ? Arrival::none
                           : tick <= 240 ? Arrival::reinforcement
                                         : Arrival::supply;
        const auto result = port.advance(stamp, offer);
        if (tick % 60 != 0)
            REQUIRE(result == Error::busy);
        else if (tick == 240 || tick > 360)
            REQUIRE(result == Error::capacity);
        else
            REQUIRE(result == std::nullopt);
        REQUIRE(port.advance(stamp, Arrival::supply) == Error::order);
        if (tick == 120)
            CHECK(port.state() == Support{82, 1, 0});
    }
    CHECK(port.state() == Support{100, 2, 2});
}

TEST_CASE("a malformed delivery cannot replay a completed boundary or cancel repair",
          "[region][malformed]") {
    Destination port;
    for (unsigned tick = 2; tick < 60; tick += 2)
        REQUIRE(port.advance({{tick}}, Arrival::none) == std::nullopt);
    CHECK(port.advance({{60}}, std::bit_cast<Arrival>(std::uint8_t{9})) == Error::invalid);
    CHECK(port.state() == Support{81, 0, 0});
    CHECK(port.advance({{60}}, Arrival::supply) == Error::order);
    CHECK(port.advance({{62}}, Arrival::none) == std::nullopt);
    CHECK(port.state() == Support{81, 0, 0});
}

TEST_CASE("the same strike and defense keep police and travel on the regional clock",
          "[region][security]") {
    using namespace security;
    using combat::Ship;
    for (auto rate : {Scale::full, Scale::half, Scale::quarter}) {
        Clock clock(rate);
        Encounter game;
        const auto actor = std::get<Control>(game.connect(Ship::player));
        const auto target = std::get<Control>(game.connect(Ship::rival));
        const auto second = rate == Scale::full ? 1s : rate == Scale::half ? 2s : 4s;
        for (auto now = 1ms; now <= second * 60 + 134ms; now += 1ms) {
            if (!std::get<bool>(clock.begin(now)))
                continue;
            const auto next = clock.published().flight.value + 2;
            if (next > 2)
                (void)std::get<Boundary>(game.advance({next - 1}));
            const auto barrier = std::get<Boundary>(game.advance({next}));
            if (next == 2) {
                REQUIRE(game.strike(actor, barrier) == Result<Verdict>{Verdict::crime});
                REQUIRE(game.act(target, barrier, {Source::tractor, Ship::player}) ==
                        Result<Verdict>{Verdict::defense});
            }
            REQUIRE(std::get<Time>(clock.finish(now)).flight == barrier.tick);
            if (next == 300) {
                CHECK(now == second * 5);
                CHECK(game.response(Ship::player) == Response{{2}});
                CHECK(game.transfer_hold(Ship::player) == Error::busy);
            }
            if (next == 602) {
                CHECK(game.response(Ship::player) == Response{{2}, {302}, {602}});
                CHECK(game.transfer_hold(Ship::player) == Error::invalid);
            }
            if (next == 3600) {
                CHECK(now == second * 60);
                CHECK(game.cross(target, barrier, 2) == Result<Boundary>{Error::busy});
            }
            if (next == 3602) {
                REQUIRE(std::holds_alternative<Boundary>(game.cross(target, barrier, 2)));
                break;
            }
        }
        CHECK(clock.published().flight == Tick{3602});
    }
}

TEST_CASE("a late owner cannot move the next capacity offer", "[fleet][soak][capacity]") {
    CHECK_FALSE(screen::due(33333333ns, 0));
    REQUIRE(screen::due(70ms, 0));
    CHECK(screen::deadline(1) == 66666666ns);
    CHECK(screen::due(71ms, 1));
    CHECK_FALSE(screen::due(99999999ns, 2));
    CHECK(screen::due(100ms, 2));
    CHECK(screen::deadline(1800) == 60033333333ns);
}

TEST_CASE("a stalled local owner does not erase the other region's results", "[fleet][soak]") {
    std::array<screen::Lane, 2> lanes{};
    lanes[0].world = 7;
    lanes[1].world = 8;
    lanes[0].samples.push_back({100ms, 101ms, 24ms, {}, {}, {}});
    std::ostringstream log;
    screen::summarize(log, lanes, 1800);
    CHECK(log.str().find("lane=0 late=1 unserved=1799") != std::string::npos);
    CHECK(log.str().find("lane=1 late=0 unserved=1800") != std::string::npos);
    lanes[1].world = 7;
    REQUIRE_THROWS_AS(screen::summarize(log, lanes, 1800), std::runtime_error);
}

TEST_CASE("pressure counts actual refusals without changing the admitted dense fleet",
          "[fleet][soak]") {
    const auto trial = std::make_unique<Trial>(Density::dense);
    const auto baseline = std::make_unique<Scenario>(Density::dense);
    for (unsigned step = 0; step < 60; ++step) {
        trial->step(step < 30 ? 3 : 0);
        baseline->step();
        REQUIRE(trial->scene.totals() == baseline->totals());
    }
    CHECK(trial->refused_shots == 90000);
    CHECK(trial->refused_views == 90);
    trial->scene.step(Scenario::Refill::hold);
    REQUIRE_THROWS(trial->step(1));
}

TEST_CASE("the timed workload uses the closed fleet's delivery schedule", "[fleet][soak]") {
    const auto trial = std::make_unique<Trial>(Density::sparse);
    for (unsigned step = 1; step <= 300; ++step) {
        trial->step(0);
        if (step == 29)
            REQUIRE(trial->port.state() == Support{80, 0, 0});
        if (step == 60)
            CHECK(trial->port.state() == Support{82, 1, 1});
        if (step == 210)
            CHECK(trial->port.state() == Support{87, 1, 2});
    }
    CHECK(trial->port.state() == Support{90, 2, 2});
}

TEST_CASE("a partial last second still accounts for every admitted pulse", "[fleet][soak]") {
    const auto trial = std::make_unique<Trial>(Density::sparse);
    REQUIRE_THROWS_AS(trial->step(1025), std::invalid_argument);
    for (unsigned step = 0; step < 47; ++step)
        trial->step(1);
    std::uint64_t accepted{};
    for (std::size_t i = 0; i < craft; ++i)
        accepted += trial->scene.activity(i).launches;
    REQUIRE(accepted > 20000);
    trial->drain();
    const auto &total = trial->scene.totals();
    CHECK(total.live_pulses == 0);
    CHECK(total.hits + total.misses == accepted);
}

struct Run {
    Clock clock;
    std::unique_ptr<Scenario> scene;
    Destination port;
    std::chrono::milliseconds wall{};
    Run(Density density, Scale rate)
        : clock(rate), scene(std::make_unique<Scenario>(density, reference_seed)) {}

    void step() {
        do {
            wall += 1ms;
        } while (!std::get<bool>(clock.begin(wall)));
        scene->step();
        const auto stamp = std::get<Time>(clock.finish(wall));
        REQUIRE(stamp.flight.value == scene->totals().steps);
        // Same external events by simulation tick, independent of real industry.
        const auto tick = stamp.flight.value;
        const auto delivery = tick == 120 || tick == 420  ? Arrival::supply
                              : tick == 60 || tick == 600 ? Arrival::reinforcement
                                                          : Arrival::none;
        REQUIRE(port.advance(stamp, delivery) == std::nullopt);
    }
    void compare(const Run &other) const {
        REQUIRE(scene->totals() == other.scene->totals());
        REQUIRE(port.state() == other.port.state());
        for (std::size_t i = 0; i < craft; ++i) {
            const auto a = scene->state(i), b = other.scene->state(i);
            // Independent domains have different world IDs, not different generations.
            REQUIRE(a.id.slot == b.id.slot);
            REQUIRE(a.id.generation == b.id.generation);
            REQUIRE(a.position_metres == b.position_metres);
            REQUIRE(a.rotation_xyzw == b.rotation_xyzw);
            REQUIRE(a.velocity_mps == b.velocity_mps);
            REQUIRE(a.angular_velocity_rps == b.angular_velocity_rps);
            REQUIRE(scene->activity(i) == other.scene->activity(i));
        }
    }
};

TEST_CASE("equal simulated time preserves active fleets and controlled deliveries",
          "[region][equivalence]") {
    for (auto density : {Density::sparse, Density::dense}) {
        Run full(density, Scale::full), half(density, Scale::half),
            quarter(density, Scale::quarter);
        for (unsigned step = 1; step <= 360; ++step) {
            full.step();
            half.step();
            quarter.step();
            if (step % 30 == 0) {
                full.compare(half);
                full.compare(quarter);
            }
        }
        CHECK(full.wall == 12s);
        CHECK(half.wall == 24s);
        CHECK(quarter.wall == 48s);
        CHECK(full.port.state() == Support{92, 2, 2});
        const auto &total = full.scene->totals();
        CHECK(total.sweeps == 7200000);
        CHECK(total.hits + total.misses == 120000);
        CHECK(total.live_pulses == 10000);
        CHECK(total.views == 1536);
        std::cout << "equal_fleet_wall_ms=" << full.wall.count() << ',' << half.wall.count() << ','
                  << quarter.wall.count() << " hits=" << total.hits
                  << " replacements=" << total.replacements << '\n';
    }
}
} // namespace
