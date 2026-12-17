#include "client/prediction/fighter.hpp"
#include "server/fighter_authority.hpp"
#include "simulation/region_clock.hpp"
#include <catch2/catch_test_macros.hpp>
#include <thread>

namespace {
using namespace ngen;
using server::FighterAuthority;
using Action = FighterAuthority::Action;
namespace pilot = net::pilot;
constexpr net::Peer peer{29, 3}, reconnect{29, 4};
constexpr std::uint64_t carrier = 5, fighter = 6;
const Result<pilot::Snapshot> stale = Error::stale, busy = Error::busy;

template <class T> T present(const std::optional<T> &value) {
    if (value)
        return *value;
    FAIL("missing expected state or receipt");
}

struct Pair {
    std::unique_ptr<FighterAuthority> host = std::get<std::unique_ptr<FighterAuthority>>(
        FighterAuthority::create({peer.identity, carrier}, {23}, fighter));
    pilot::Snapshot granted = std::get<pilot::Snapshot>(host->grant(peer));
    pilot::Snapshot act(const pilot::Snapshot &from, Action action) {
        return std::get<pilot::Snapshot>(host->request(peer, from.lease, action));
    }
    pilot::Snapshot deploy() { return act(granted, Action::deploy); }
    server::FighterTick step() { return std::get<server::FighterTick>(host->step()); }
    flight::Snapshot pose(std::uint64_t vessel) const { return present(host->state(vessel)); }
};

auto thrust(const pilot::Snapshot &ack, std::uint64_t sequence = 1) {
    return std::get<pilot::InputWire>(pilot::encode(
        pilot::Input{ack.lease, {ack.tick.value + 1}, sequence, {1, 0, 0}, {}, false}));
}

TEST_CASE_METHOD(Pair, "a carrier admits one fighter into its buffered world",
                 "[fighter][deploy]") {
    REQUIRE(granted.lease.vessel == carrier);
    REQUIRE_FALSE(host->state(fighter));
    CHECK(host->request({30, 3}, granted.lease, Action::deploy) == stale);
    const auto ready = deploy();
    CHECK(ready.lease.vessel == carrier);
    CHECK(ready.lease.version > granted.lease.version);
    const auto large = pose(carrier).body;
    const auto small = pose(fighter).body;
    REQUIRE(large.id.world == small.id.world);
    CHECK(large.id != small.id);
    CHECK(large.mass_kg == 160000);
    CHECK(small.mass_kg == 1000);
    CHECK(small.position_metres[0] == large.position_metres[0] + 32);
    CHECK(host->request(peer, ready.lease, Action::deploy) == busy);
    CHECK(pose(fighter).body.id == small.id);
}

TEST_CASE_METHOD(Pair, "both cameras are ready before switch acknowledgment",
                 "[fighter][preview]") {
    const auto ready = deploy();
    client::FighterView view({carrier, fighter});
    const auto large = pose(carrier), small = pose(fighter);
    REQUIRE(std::holds_alternative<std::monostate>(view.preload(ready, large, small)));
    CHECK(present(view.preview(carrier)).ship.position_metres == ready.position_metres);
    CHECK(present(view.preview(fighter)).camera.position_metres == small.body.position_metres);
    CHECK_FALSE(view.preview(99));
    CHECK(view.confirmed() == ready.lease);
    auto early = ready;
    early.lease.vessel = fighter;
    CHECK(present(host->submit(peer, thrust(early))).verdict == pilot::Verdict::denied);
    const auto switched = act(ready, Action::fighter);
    const auto delayed = std::get<pilot::SnapshotWire>(pilot::encode(switched));
    CHECK(view.confirmed() == ready.lease);
    CHECK(present(host->submit(peer, thrust(ready))).verdict == pilot::Verdict::denied);
    const auto ack = std::get<pilot::Snapshot>(pilot::decode_snapshot(delayed));
    REQUIRE(std::holds_alternative<std::monostate>(view.preload(ack, large, small)));
    CHECK(view.confirmed() == switched.lease);
    CHECK(present(view.preview(carrier)).ship.position_metres == ready.position_metres);
}

TEST_CASE_METHOD(Pair, "late camera updates cannot undo recall or mix ticks", "[fighter][late]") {
    const auto ready = deploy();
    client::FighterView view({carrier, fighter});
    const auto previous = pose(carrier), small = pose(fighter);
    const auto delayed = act(ready, Action::fighter);
    const auto home = act(delayed, Action::recall);
    REQUIRE(std::holds_alternative<std::monostate>(view.preload(home, previous, {})));
    const Result<std::monostate> refused = Error::stale;
    CHECK(view.preload(delayed, previous, small) == refused);
    CHECK_FALSE(view.preview(fighter));
    CHECK(view.confirmed() == home.lease);
    const auto fresh = act(home, Action::deploy);
    Pair foreign;
    foreign.deploy();
    CHECK(view.preload(fresh, previous, foreign.pose(fighter)) == refused);
    const auto now = present(step().snapshot);
    const auto current = pose(carrier);
    CHECK(view.preload(now, current, small) == refused);
    CHECK_FALSE(view.preview(fighter));
    REQUIRE(std::holds_alternative<std::monostate>(view.preload(now, current, pose(fighter))));
    CHECK(view.preload(fresh, previous, small) == refused);
    CHECK(view.confirmed() == now.lease);
}

TEST_CASE_METHOD(Pair, "a distant coasting fighter cannot freeze carrier updates",
                 "[fighter][far]") {
    client::FighterView view({carrier, fighter});
    auto ack = act(deploy(), Action::fighter);
    REQUIRE(
        std::holds_alternative<std::monostate>(view.preload(ack, pose(carrier), pose(fighter))));
    for (std::uint64_t seq = 1; seq <= 12000; ++seq) {
        if (ack.lease.vessel == fighter)
            REQUIRE_FALSE(host->submit(peer, thrust(ack, seq)));
        ack = present(step().snapshot);
    }
    REQUIRE(ack.lease.vessel == carrier);
    const auto small = pose(fighter);
    REQUIRE(small.body.position_metres[0] > 16384);
    REQUIRE(std::holds_alternative<std::monostate>(view.preload(ack, pose(carrier), small)));
    CHECK(view.confirmed() == ack.lease);
    CHECK(present(view.preview(carrier)).camera.position_metres == ack.position_metres);
    CHECK(present(view.preview(fighter)).ship.position_metres == small.body.position_metres);
}

TEST_CASE_METHOD(Pair, "an input never follows the pilot to another hull", "[fighter][input]") {
    const auto ready = deploy();
    REQUIRE_FALSE(host->submit(peer, thrust(ready)));
    const auto remote = act(ready, Action::fighter);
    CHECK(present(host->submit(peer, thrust(ready))).verdict == pilot::Verdict::denied);
    REQUIRE_FALSE(host->submit(peer, thrust(remote)));
    CHECK(present(host->submit(peer, thrust(remote))).verdict == pilot::Verdict::replay);
    CHECK(present(host->submit(peer, thrust(remote, 2))).verdict == pilot::Verdict::busy);
    const auto tick = step();
    REQUIRE(present(tick.applied).receipt == pilot::Receipt{Tick{1}, 1, pilot::Verdict::applied});
    CHECK(present(tick.applied).lease == remote.lease);
    const auto current = present(tick.snapshot);
    REQUIRE(current.lease == remote.lease);
    const auto speed = current.velocity_mps[0];
    CHECK(speed > 0);
    CHECK(pose(carrier).body.velocity_mps[0] == 0);
    REQUIRE_FALSE(host->submit(peer, thrust(current, 2)));
    const auto home = act(remote, Action::carrier);
    REQUIRE(home.applied_sequence == 0);
    CHECK(present(host->submit(peer, thrust(current, 2))).verdict == pilot::Verdict::denied);
    REQUIRE_FALSE(host->submit(peer, thrust(home)));
    REQUIRE(present(step().snapshot).velocity_mps[0] > 0);
    CHECK(pose(fighter).body.velocity_mps[0] == speed);
    CHECK(pose(fighter).body.position_metres[0] > current.position_metres[0]);
}

TEST_CASE_METHOD(Pair, "heartbeat expiry and reconnect precede a quarter-speed flight pair",
                 "[fighter][region]") {
    using namespace std::chrono_literals;
    region::Clock clock(region::Scale::quarter);
    const auto remote = act(deploy(), Action::fighter);
    const auto wire = thrust(remote);
    REQUIRE_FALSE(host->submit(peer, wire));
    // Test heartbeat every 20 wall ms. Stop receiving after 40 ms. The
    // fixture expires a silent peer after 60 ms, before any flight is due.
    auto heard = 0ms;
    unsigned polls{};
    for (auto now = 20ms; now <= 100ms; now += 20ms) {
        ++polls;
        if (now <= 40ms)
            heard = now;
        if (now - heard >= 60ms)
            host->revoke(peer);
        if (now == 80ms)
            CHECK(host->grant(reconnect) == busy);
        REQUIRE(clock.begin(now) == Result<bool>{false});
    }
    CHECK(polls == 5);
    const auto home = std::get<pilot::Snapshot>(host->grant(reconnect));
    CHECK(home.tick == remote.tick);
    CHECK(home.lease.version > remote.lease.version);
    CHECK(home.lease.vessel == carrier);
    CHECK(present(host->submit(reconnect, wire)).verdict == pilot::Verdict::denied);
    REQUIRE(clock.begin(134ms) == Result<bool>{true});
    REQUIRE_FALSE(step().applied);
    const auto second = step();
    CHECK_FALSE(second.applied);
    CHECK(present(second.snapshot).tick == std::get<region::Time>(clock.finish(135ms)).flight);
    CHECK(pose(fighter).body.velocity_mps[0] == 0);
}

TEST_CASE_METHOD(Pair, "another thread cannot switch or revoke control", "[fighter][owner]") {
    const auto ready = deploy();
    Result<pilot::Snapshot> changed = Error::invalid;
    std::thread competitor([&] {
        changed = host->request(peer, ready.lease, Action::fighter);
        host->revoke(peer);
    });
    competitor.join();
    REQUIRE(changed == Result<pilot::Snapshot>{Error::order});
    CHECK(host->grant(peer) == Result<pilot::Snapshot>{ready});
    CHECK_FALSE(host->submit(peer, thrust(ready)));
}

TEST_CASE_METHOD(Pair, "disconnect cancels staged input and coasts both hulls",
                 "[fighter][disconnect]") {
    const auto remote = act(deploy(), Action::fighter);
    REQUIRE_FALSE(host->submit(peer, thrust(remote)));
    host->revoke(peer);
    const auto tick = step();
    CHECK_FALSE(tick.applied);
    CHECK_FALSE(tick.snapshot);
    CHECK(pose(fighter).body.velocity_mps[0] == 0);
    CHECK(pose(carrier).body.velocity_mps[0] == 0);
    CHECK(host->request(peer, remote.lease, Action::carrier) == stale);
    const auto fresh = std::get<pilot::Snapshot>(host->grant(reconnect));
    CHECK(fresh.lease.vessel == carrier);
    CHECK(fresh.applied_sequence == 0);
    CHECK(present(host->submit(reconnect, thrust(remote))).verdict == pilot::Verdict::denied);
}

TEST_CASE("carrier loss removes the link but not the fighter", "[fighter][carrier]") {
    for (const bool disconnect_first : {false, true}) {
        Pair pair;
        const auto remote = pair.act(pair.deploy(), Action::fighter);
        const auto id = pair.pose(fighter).body.id;
        auto &host = *pair.host;
        REQUIRE_FALSE(host.submit(peer, thrust(remote)));
        if (disconnect_first)
            host.revoke(peer);
        REQUIRE(std::holds_alternative<std::monostate>(host.destroy(pair.pose(carrier).body.id)));
        CHECK_FALSE(host.state(carrier));
        CHECK(host.request(peer, remote.lease, Action::carrier) == stale);
        host.revoke(peer);
        CHECK(host.grant(reconnect) == Result<pilot::Snapshot>{Error::closed});
        const auto tick = pair.step();
        CHECK_FALSE(tick.snapshot);
        CHECK_FALSE(tick.applied);
        CHECK(pair.pose(fighter).body.id == id);
        CHECK(pair.pose(fighter).body.velocity_mps[0] == 0);
    }
}

TEST_CASE("fighter destruction fences a competing switch or recall", "[fighter][loss]") {
    for (const bool switch_first : {true, false}) {
        Pair pair;
        const auto ready = pair.deploy();
        const auto id = pair.pose(fighter).body.id;
        auto &host = *pair.host;
        auto before = ready;
        if (switch_first) {
            before = pair.act(ready, Action::fighter);
            REQUIRE_FALSE(host.submit(peer, thrust(before)));
        }
        REQUIRE(std::holds_alternative<std::monostate>(host.destroy(id)));
        REQUIRE_FALSE(host.state(fighter));
        CHECK(host.request(peer, before.lease, Action::recall) == stale);
        CHECK(host.request(peer, ready.lease, Action::fighter) == stale);
        const auto tick = pair.step();
        CHECK_FALSE(tick.applied);
        const auto home = present(tick.snapshot);
        REQUIRE(home.lease.vessel == carrier);
        CHECK(home.lease.version > before.lease.version);
        CHECK(host.destroy(id) == Result<std::monostate>{Error::stale});
        CHECK(host.request(peer, home.lease, Action::deploy) ==
              Result<pilot::Snapshot>{Error::closed});
    }
}

TEST_CASE_METHOD(Pair, "past 50 m recall waits and past 1 km control returns home",
                 "[fighter][link]") {
    auto remote = act(deploy(), Action::fighter);
    bool distant{};
    for (std::uint64_t seq = 1; seq <= 1500; ++seq) {
        REQUIRE_FALSE(host->submit(peer, thrust(remote, seq)));
        const auto tick = step();
        REQUIRE(present(tick.applied).receipt.sequence == seq);
        const auto current = present(tick.snapshot);
        const auto x = pose(fighter).body.position_metres[0];
        if (x > 1000) {
            REQUIRE(distant);
            REQUIRE(current.lease.vessel == carrier);
            REQUIRE(present(tick.applied).lease == remote.lease);
            CHECK(current.lease.version > remote.lease.version);
            CHECK(current.applied_sequence == 0);
            CHECK(present(host->submit(peer, thrust(remote, seq + 1))).verdict ==
                  pilot::Verdict::denied);
            CHECK(host->request(peer, current.lease, Action::fighter) == busy);
            CHECK(host->request(peer, current.lease, Action::recall) == busy);
            REQUIRE_FALSE(host->submit(peer, thrust(current)));
            const auto next = present(step().applied);
            CHECK(next.lease == current.lease);
            CHECK(next.receipt.sequence == 1);
            CHECK(pose(fighter).body.position_metres[0] > x);
            return;
        }
        REQUIRE(current.lease == remote.lease);
        remote = current;
        if (!distant && x > 50) {
            REQUIRE(host->request(peer, remote.lease, Action::recall) == busy);
            CHECK(host->grant(peer) == Result<pilot::Snapshot>{remote});
            distant = true;
        }
    }
    FAIL("the fighter never left the carrier link");
}

TEST_CASE_METHOD(Pair, "recall retires the old body and fences delayed loss", "[fighter][recall]") {
    const auto ready = deploy();
    const auto old = pose(fighter).body.id;
    const auto remote = act(ready, Action::fighter);
    REQUIRE_FALSE(host->submit(peer, thrust(remote)));
    const auto home = act(remote, Action::recall);
    CHECK(home.lease.vessel == carrier);
    CHECK_FALSE(host->state(fighter));
    CHECK(host->request(peer, remote.lease, Action::carrier) == stale);
    CHECK_FALSE(step().applied);
    const auto fresh = act(home, Action::deploy);
    CHECK(pose(fighter).body.id != old);
    CHECK(host->destroy(old) == Result<std::monostate>{Error::stale});
    CHECK(host->request(peer, ready.lease, Action::recall) == stale);
    CHECK(host->grant(peer) == Result<pilot::Snapshot>{fresh});
}

TEST_CASE_METHOD(Pair, "handoffs version the seat independently of admissions",
                 "[fighter][switch]") {
    const auto ready = deploy();
    const auto remote = act(ready, Action::fighter);
    REQUIRE(remote.lease.vessel == fighter);
    REQUIRE(remote.lease.version > ready.lease.version);
    CHECK(host->grant(peer) == Result<pilot::Snapshot>{remote});
    CHECK(host->grant(reconnect) == busy);
    const auto home = act(remote, Action::carrier);
    CHECK(home.lease.vessel == carrier);
    CHECK(home.lease.version > remote.lease.version);
    CHECK(host->request(peer, ready.lease, Action::fighter) == stale);
    host->revoke(peer);
    CHECK(host->grant(peer) == stale);
    const auto next = std::get<pilot::Snapshot>(host->grant(reconnect));
    CHECK(next.lease.vessel == carrier);
    CHECK(next.lease.version > home.lease.version);
    host->revoke(peer);
    CHECK(host->grant(reconnect) == Result<pilot::Snapshot>{next});
    CHECK(host->request(peer, next.lease, Action::fighter) == stale);
}
} // namespace
