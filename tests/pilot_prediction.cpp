#include "client/prediction/pilot.hpp"
#include "client/region_route.hpp"
#include "net/replication/channel.hpp"
#include "server/pilot_authority.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace ngen;
using client::PilotPrediction;
using server::PilotAuthority;
namespace pilot = net::pilot;
namespace rep = net::replication;
using ViewReply = Result<rep::Feedback>;

namespace {
constexpr net::Peer peer{1, 1};
constexpr flight::Pilot thrust{{1, 0, 0}, {}, false};
struct Fixture {
    explicit Fixture(std::span<const physics::Box> obstacles = {})
        : authority(std::get<std::unique_ptr<PilotAuthority>>(
              PilotAuthority::create({peer.identity, 5}, {42}, obstacles))),
          initial(std::get<pilot::Snapshot>(authority->grant(peer))),
          client(std::get<std::unique_ptr<PilotPrediction>>(
              PilotPrediction::open(initial, obstacles))) {}

    pilot::Input predict(flight::Pilot input = thrust) {
        return std::get<pilot::Input>(client->predict(input));
    }
    std::optional<pilot::Receipt> forward(const pilot::Input &input) {
        return authority->submit(peer, std::get<pilot::InputWire>(pilot::encode(input)));
    }
    pilot::Snapshot step() {
        const auto tick = std::get<server::PilotTick>(authority->step());
        if (!tick.snapshot)
            throw std::logic_error("authority did not publish a snapshot");
        receipt = tick.receipt;
        return *tick.snapshot;
    }
    client::Correction deliver(const pilot::Snapshot &snapshot) {
        const auto wire = std::get<pilot::SnapshotWire>(pilot::encode(snapshot));
        return std::get<client::Correction>(
            client->reconcile(std::get<pilot::Snapshot>(pilot::decode_snapshot(wire))));
    }

    std::unique_ptr<PilotAuthority> authority;
    pilot::Snapshot initial;
    std::unique_ptr<PilotPrediction> client;
    std::optional<pilot::Receipt> receipt;
};

double percentile(const std::vector<double> &sorted, std::size_t percent) {
    return sorted.at((sorted.size() * percent + 99) / 100 - 1);
}

void distribution(std::string_view name, const std::vector<double> &sorted) {
    std::cout << name << " samples=" << sorted.size() << " p50_m=" << percentile(sorted, 50)
              << " p95_m=" << percentile(sorted, 95) << " p99_m=" << percentile(sorted, 99)
              << " max_m=" << sorted.back() << '\n';
}

void measure(std::string_view name, std::span<const physics::Box> obstacles) {
    constexpr std::size_t duration = 360;
    Fixture fixture(obstacles);
    std::array<pilot::Input, duration> inputs{};
    std::size_t issued{}, replayed{}, applied{}, lost{}, delayed{}, reordered{}, suppressed{};
    std::uint64_t last_applied{};
    std::vector<double> metres, resting_at_wall;
    metres.reserve(duration);
    resting_at_wall.reserve(duration);
    auto latest = fixture.initial;
    auto withheld = fixture.initial;
    for (std::size_t tick = 0; tick < duration; ++tick) {
        CAPTURE(tick);
        // Predict three ticks ahead of the next server step. This is a fixed
        // trace of message delivery decisions, not wall-clock network pacing.
        const auto lead = std::min(duration, tick + 4);
        for (; issued < lead; ++issued) {
            auto action = thrust;
            if (issued >= 240 && obstacles.empty())
                action.rotation[2] = .25F;
            inputs[issued] = fixture.predict(action);
        }
        if (tick > 0 && (tick - 1) % 17 == 3) {
            const auto receipt = fixture.forward(inputs[tick - 1]);
            CHECK(receipt == pilot::Receipt{latest.tick, inputs[tick - 1].sequence,
                                            pilot::Verdict::wrong_tick});
            ++delayed;
        }
        const bool drop = tick % 11 == 5;
        const bool lag = tick % 17 == 3;
        if (!drop && !lag) {
            REQUIRE_FALSE(fixture.forward(inputs[tick]));
        } else {
            ++lost;
        }
        latest = fixture.step();
        if (drop || lag) {
            CHECK_FALSE(fixture.receipt);
            CHECK(latest.applied_sequence == last_applied);
        } else {
            ++applied;
            CHECK(inputs[tick].sequence > last_applied);
            last_applied = inputs[tick].sequence;
            CHECK(fixture.receipt ==
                  pilot::Receipt{latest.tick, last_applied, pilot::Verdict::applied});
            CHECK(latest.applied_sequence == last_applied);
        }
        if (tick % 7 == 2 && tick + 1 < duration) {
            withheld = latest;
            continue;
        }
        if (tick % 13 == 6 && tick + 1 < duration) {
            ++suppressed;
            continue;
        }
        const auto report = fixture.deliver(latest);
        replayed += report.replayed;
        REQUIRE(report.metres);
        const auto correction = report.metres.value_or(-1);
        metres.push_back(correction);
        if (!obstacles.empty() && latest.position_metres[0] > 2.9 &&
            std::abs(latest.velocity_mps[0]) < .2F)
            resting_at_wall.push_back(correction);
        if (withheld.tick != fixture.initial.tick) {
            const auto predicted = fixture.client->predicted();
            CHECK(std::get<Error>(fixture.client->reconcile(withheld)) == Error::stale);
            CHECK(fixture.client->predicted() == predicted);
            withheld = fixture.initial;
            ++reordered;
        }
    }
    CHECK(fixture.client->predicted() == latest);
    CHECK(applied + lost == duration);
    CHECK(replayed > duration);
    CHECK(delayed > 0);
    CHECK(reordered > 0);
    CHECK(suppressed > 0);
    REQUIRE_FALSE(metres.empty());
    std::ranges::sort(metres);
    CHECK(metres.back() > 0);
    if (obstacles.empty()) {
        CHECK(latest.position_metres[0] > 50);
        CHECK(latest.angular_velocity_rps[2] > 0);
        CHECK(percentile(metres, 95) < .5);
    } else {
        // The wall's near face is x=5 m; the ship's 2 m hull half-width
        // arrests positive thrust at x=3 m instead of traversing the wall.
        CHECK(latest.position_metres[0] > 2.9);
        CHECK(latest.position_metres[0] < 3.1);
        CHECK(std::abs(latest.velocity_mps[0]) < .2F);
        REQUIRE(resting_at_wall.size() > 100);
        std::ranges::sort(resting_at_wall);
        distribution("settled_at_wall", resting_at_wall);
    }
    distribution(name, metres);
    std::cout << name << " applied=" << applied << " missed=" << lost << " delayed=" << delayed
              << " snapshot_dropped=" << suppressed << " snapshot_reordered=" << reordered
              << " replayed=" << replayed << '\n';
}
} // namespace

TEST_CASE("prediction responds locally and replays only the surviving future input") {
    Fixture fixture;
    const auto lost = fixture.predict();
    CHECK(fixture.client->predicted().position_metres[0] > 0);
    CHECK(fixture.authority->snapshot() == fixture.initial);
    const auto pending = fixture.predict();
    CHECK(fixture.client->predicted().applied_sequence == 0);
    const auto before = fixture.client->predicted();

    const auto missed = fixture.step();
    CHECK(missed.applied_sequence == 0);
    const auto corrected = fixture.deliver(missed);
    CHECK(corrected.retired == 1);
    CHECK(corrected.replayed == 1);
    REQUIRE(corrected.metres > 0.0);
    CHECK(fixture.client->predicted().tick == before.tick);
    CHECK(fixture.client->predicted().position_metres[0] < before.position_metres[0]);
    REQUIRE_FALSE(fixture.forward(pending));
    const auto confirmed = fixture.step();
    CHECK(confirmed.applied_sequence == pending.sequence);
    CHECK(fixture.client->predicted().position_metres == confirmed.position_metres);
    CHECK(fixture.deliver(confirmed).replayed == 0);
    CHECK(fixture.client->predicted() == confirmed);
    CHECK(fixture.forward(lost) ==
          pilot::Receipt{confirmed.tick, lost.sequence, pilot::Verdict::replay});
    CHECK(std::get<Error>(fixture.client->reconcile(missed)) == Error::stale);
}

TEST_CASE("prediction bounds pending input and rejects invalid corrections atomically") {
    Fixture fixture;
    auto invalid = thrust;
    invalid.thrust[2] = std::numeric_limits<float>::quiet_NaN();
    CHECK(std::get<Error>(fixture.client->predict(invalid)) == Error::invalid);
    CHECK(fixture.client->predicted() == fixture.initial);
    for (std::size_t i = 0; i < PilotPrediction::capacity; ++i)
        CHECK(fixture.predict().sequence == i + 1);
    CHECK(std::get<Error>(fixture.client->predict(thrust)) == Error::capacity);
    const auto predicted = fixture.client->predicted();
    const auto base = fixture.step();
    auto bad = base;
    ++bad.lease.version;
    CHECK(std::get<Error>(fixture.client->reconcile(bad)) == Error::stale);
    bad = base;
    ++bad.frame_epoch;
    CHECK(std::get<Error>(fixture.client->reconcile(bad)) == Error::stale);
    bad = base;
    bad.applied_sequence = 2;
    CHECK(std::get<Error>(fixture.client->reconcile(bad)) == Error::invalid);
    bad = base;
    bad.rotation_xyzw = {};
    CHECK(std::get<Error>(fixture.client->reconcile(bad)) == Error::invalid);
    bad = base;
    bad.velocity_mps[1] = 1000;
    CHECK(std::get<Error>(fixture.client->reconcile(bad)) == Error::invalid);
    CHECK(fixture.client->predicted() == predicted);
    const auto correction = fixture.deliver(base);
    CHECK(correction.retired == 1);
    CHECK(correction.replayed == PilotPrediction::capacity - 1);
    CHECK(fixture.predict().sequence == PilotPrediction::capacity + 1);
}

TEST_CASE("a server tick ahead of prediction restores the full native motion without a sample") {
    Fixture fixture;
    auto spinning = thrust;
    spinning.rotation[1] = 1.F;
    REQUIRE_FALSE(fixture.forward(fixture.predict(spinning)));
    static_cast<void>(fixture.step());
    const auto ahead = fixture.step();
    CHECK(ahead.velocity_mps[0] > 0);
    CHECK(ahead.angular_velocity_rps[1] > 0);
    const auto correction = fixture.deliver(ahead);
    CHECK_FALSE(correction.metres);
    CHECK(correction.replayed == 0);
    CHECK(fixture.client->predicted() == ahead);
    REQUIRE_FALSE(fixture.forward(fixture.predict(spinning)));
    CHECK(fixture.client->predicted().position_metres == fixture.step().position_metres);
}

TEST_CASE("a regional pause stops prediction until the next owner is admitted", "[route]") {
    Fixture fixture;
    client::RegionRoute route({.region = 7, .vessel = 5});
    const client::RegionOwner north{7, 1, 4, 42, {1}};
    rep::Sender source({5, 1000});
    const std::array world{rep::Candidate{5, {}}};
    const auto base = std::get<rep::Frame>(source.publish({1}, world));
    const auto admit = [&](client::RegionOwner owner, const pilot::Snapshot &state) {
        return route.admit(owner, state, base.bytes());
    };
    REQUIRE(std::holds_alternative<rep::Feedback>(admit(north, fixture.initial)));
    const auto first = std::get<pilot::Input>(route.predict(thrust));
    REQUIRE(first.tick == Tick{2});
    route.pause();
    CHECK(route.predict(thrust) == Result<pilot::Input>{Error::closed});
    CHECK(admit(north, fixture.initial) == ViewReply{Error::stale});
    auto fresh = fixture.initial;
    fresh.lease.authority = 43;
    const client::RegionOwner south{7, 2, 5, 43, {1}};
    CHECK(admit({7, 1, 5, 43, {1}}, fresh) == ViewReply{Error::stale});
    CHECK(admit({7, 2, 4, 42, {1}}, fixture.initial) == ViewReply{Error::stale});
    CHECK(admit(south, fixture.initial) == ViewReply{Error::invalid});
    auto swapped = fresh;
    swapped.lease.vessel = 6;
    CHECK(admit(south, swapped) == ViewReply{Error::invalid});
    REQUIRE(std::holds_alternative<rep::Feedback>(admit(south, fresh)));
    const auto next = std::get<pilot::Input>(route.predict(thrust));
    CHECK(next.tick == Tick{2});
    CHECK(next.sequence == 1);
    CHECK(next.lease == fresh.lease);
}

TEST_CASE("only confirmed flight from the pinned server sets the handoff floor", "[route]") {
    Fixture fixture;
    client::RegionRoute route({.region = 7, .vessel = 5});
    const client::RegionOwner north{7, 1, 4, 42, {1}};
    rep::Sender sender({5, 1000});
    const std::array world{rep::Candidate{5, {}}};
    const auto base = std::get<rep::Frame>(sender.publish({1}, world));
    REQUIRE(
        std::holds_alternative<rep::Feedback>(route.admit(north, fixture.initial, base.bytes())));
    auto other = north;
    other.server = 5;
    CHECK_FALSE(route.current(other));
    SECTION("motion before receipt") {
        const auto update = fixture.step();
        CHECK(std::get<Error>(route.reconcile(other, update)) == Error::stale);
        REQUIRE(std::holds_alternative<client::Correction>(route.reconcile(north, update)));
    }
    SECTION("receipt before motion") {
        const auto command = std::get<pilot::Input>(route.predict(thrust));
        REQUIRE_FALSE(fixture.forward(command));
        (void)fixture.step();
        if (!fixture.receipt)
            FAIL("expected a flight receipt");
        CHECK_FALSE(route.confirm(other, *fixture.receipt, command));
        REQUIRE(route.confirm(north, *fixture.receipt, command));
    }
    route.pause();
    auto rollback = fixture.initial;
    rollback.lease.authority = 43;
    CHECK(route.admit({7, 2, 4, 43, {1}}, rollback, base.bytes()) == ViewReply{Error::stale});
}

TEST_CASE("an old connection cannot replace a regional view while the pilot reconnects",
          "[route]") {
    Fixture fixture;
    const client::RegionOwner north{7, 1, 4, 42, {1}};
    const client::RegionOwner south{7, 2, 5, 43, {2}};
    client::RegionRoute route({.region = 7, .vessel = 5});
    rep::Sender source({5, 1000});
    std::array world{rep::Candidate{5, {}}, rep::Candidate{6, {50, 0, 0}}};
    const auto base = std::get<rep::Frame>(source.publish({1}, world));
    const auto ack = std::get<rep::Feedback>(route.admit(north, fixture.initial, base.bytes()));
    REQUIRE(std::holds_alternative<std::monostate>(source.feedback(rep::encode(ack))));
    world[1].position_mm[0] = 90;
    const auto delayed = std::get<rep::Frame>(source.publish({2}, world));
    route.pause();
    CHECK(route.apply(north, delayed.bytes()) == ViewReply{Error::stale});
    CHECK(route.view().items[1].position_mm[0] == 50);
    auto fresh = fixture.initial;
    fresh.tick = south.cut;
    fresh.lease.authority = south.instance;
    CHECK(route.admit(south, fresh, delayed.bytes()) == ViewReply{Error::stale});
    CHECK_FALSE(route.current(south));
    CHECK(route.view().items[1].position_mm[0] == 50);
    rep::Sender destination({5, 1000});
    world[1].position_mm[0] = 120;
    const auto full = std::get<rep::Frame>(destination.publish({2}, world));
    REQUIRE(route.admit(south, fresh, full.bytes()) ==
            ViewReply{rep::Feedback{{2}, rep::Response::applied}});
    const auto late = std::get<rep::Frame>(source.publish({3}, world));
    CHECK(route.apply(north, late.bytes()) == ViewReply{Error::stale});
    CHECK(route.view().items[1].position_mm[0] == 120);
    route.pause();
    auto rollback = fixture.initial;
    rollback.lease.authority = 44;
    CHECK(route.admit({7, 3, 4, 44, {1}}, rollback, base.bytes()) == ViewReply{Error::stale});
}

TEST_CASE("deterministic delivery faults converge in free flight and against native wall contact") {
    measure("free_flight", {});
    constexpr std::array wall{physics::Box{{1, 12, 12}, {6, 0, 0}, 1000, false}};
    measure("wall_contact_fixture", wall);
}
