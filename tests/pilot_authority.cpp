#include "server/pilot_authority.hpp"
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <random>
#include <stdexcept>

using namespace ngen;
using net::Peer;
using server::PilotAuthority;
namespace pilot = net::pilot;

namespace {
const pilot::Snapshot &published(const server::PilotTick &tick) {
    if (!tick.snapshot)
        throw std::logic_error("active control lease did not receive a snapshot");
    return *tick.snapshot;
}

pilot::Input command(const pilot::Snapshot &initial) {
    return {initial.lease, Tick{initial.tick.value + 1}, 17, {1, 0, 0}, {}, false};
}
} // namespace

TEST_CASE("only the granted connection can apply intent, and replies come from native flight") {
    constexpr Peer approved{29, 3};
    auto authority =
        std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {3}));
    CHECK(std::get<Error>(authority->grant(Peer{30, 1})) == Error::invalid);
    const auto granted = std::get<pilot::Snapshot>(authority->grant(approved));
    CHECK(granted.lease.vessel == 5);
    CHECK(granted.applied_sequence == 0);
    const auto input = command(granted);
    const auto wire = std::get<pilot::InputWire>(pilot::encode(input));
    const pilot::Receipt denied{granted.tick, input.sequence, pilot::Verdict::denied};
    CHECK(authority->submit(Peer{29, 4}, wire) == denied);
    CHECK(authority->snapshot() == granted);
    CHECK_FALSE(authority->submit(approved, wire));
    CHECK(authority->snapshot() == granted);
    CHECK(authority->submit(approved, wire) ==
          pilot::Receipt{granted.tick, input.sequence, pilot::Verdict::replay});
    auto extra = input;
    ++extra.sequence;
    CHECK(authority->submit(approved, std::get<pilot::InputWire>(pilot::encode(extra))) ==
          pilot::Receipt{granted.tick, extra.sequence, pilot::Verdict::busy});

    const auto tick = std::get<server::PilotTick>(authority->step());
    const auto &snapshot = published(tick);
    CHECK(tick.receipt == pilot::Receipt{input.tick, input.sequence, pilot::Verdict::applied});
    CHECK(snapshot.applied_sequence == input.sequence);
    CHECK(snapshot.position_metres[0] > 0);

    auto local = std::get<std::unique_ptr<flight::Flight>>(flight::Flight::create({}));
    const auto entity = local->snapshot().entity;
    REQUIRE(std::holds_alternative<std::monostate>(
        local->submit({Tick{1}, 1, entity, flight::SetMode{flight::Mode::direct}})));
    REQUIRE(std::holds_alternative<flight::Snapshot>(local->step()));
    REQUIRE(std::holds_alternative<std::monostate>(local->submit(
        {input.tick, 2, entity, flight::Pilot{input.thrust, input.rotation, false}})));
    const auto native = std::get<flight::Snapshot>(local->step());
    CHECK(snapshot.position_metres == native.body.position_metres);
    CHECK(snapshot.velocity_mps == native.body.velocity_mps);
    CHECK(snapshot.tick == native.tick);
    extra = input;
    extra.tick = Tick{native.tick.value + 1};
    CHECK(authority->submit(approved, std::get<pilot::InputWire>(pilot::encode(extra))) ==
          pilot::Receipt{native.tick, extra.sequence, pilot::Verdict::replay});
}

TEST_CASE(
    "authority closes at the native pilot position limit without publishing an unusable pose") {
    constexpr Peer peer{29, 1};
    auto authority =
        std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {3}));
    const auto initial = std::get<pilot::Snapshot>(authority->grant(peer));
    auto input = command(initial);
    input.sequence = 1;
    double last_x{};
    for (; input.sequence <= 601'000; ++input.sequence, ++input.tick.value) {
        if (authority->submit(peer, std::get<pilot::InputWire>(pilot::encode(input))))
            FAIL("legal next-tick input was refused before the boundary");
        const auto step = authority->step();
        if (const auto *error = std::get_if<Error>(&step)) {
            CHECK(*error == Error::overflow);
            CHECK(last_x > 999'998);
            CHECK_FALSE(authority->snapshot());
            CHECK(std::get<Error>(authority->step()) == Error::closed);
            CHECK(std::get<Error>(authority->grant(peer)) == Error::closed);
            return;
        }
        last_x = published(std::get<server::PilotTick>(step)).position_metres[0];
        if (last_x > 1'000'000)
            FAIL("authority published past the native pilot position limit");
    }
    FAIL("legal thrust did not reach the native pilot position limit");
}

TEST_CASE("revocation drops staged input and does not grant a fresh lease to a stale connection") {
    constexpr Peer previous{29, 1}, current{29, 2};
    auto authority =
        std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {3}));
    const auto first = std::get<pilot::Snapshot>(authority->grant(previous));
    auto input = command(first);
    const auto wire = std::get<pilot::InputWire>(pilot::encode(input));
    REQUIRE_FALSE(authority->submit(previous, wire));
    CHECK(authority->grant(current) == Result<pilot::Snapshot>{Error::busy});
    authority->revoke(previous);
    CHECK(authority->grant(previous) == Result<pilot::Snapshot>{Error::stale});
    const auto new_lease = std::get<pilot::Snapshot>(authority->grant(current));
    CHECK(new_lease.lease.version > first.lease.version);
    CHECK(authority->submit(current, wire) ==
          pilot::Receipt{first.tick, input.sequence, pilot::Verdict::denied});
    CHECK(authority->submit(previous, wire) ==
          pilot::Receipt{first.tick, input.sequence, pilot::Verdict::denied});
    authority->revoke(previous);
    const auto coasting = std::get<server::PilotTick>(authority->step());
    const auto &snapshot = published(coasting);
    CHECK_FALSE(coasting.receipt);
    CHECK(snapshot.position_metres == first.position_metres);
    input.lease = new_lease.lease;
    input.tick = Tick{snapshot.tick.value + 2};
    CHECK(authority->submit(current, std::get<pilot::InputWire>(pilot::encode(input))) ==
          pilot::Receipt{snapshot.tick, input.sequence, pilot::Verdict::wrong_tick});
    input.tick = Tick{snapshot.tick.value + 1};
    REQUIRE_FALSE(authority->submit(current, std::get<pilot::InputWire>(pilot::encode(input))));
    const auto applied = std::get<server::PilotTick>(authority->step());
    CHECK(published(applied).applied_sequence == input.sequence);
}

TEST_CASE("untrusted IDs and tick guesses cannot alter the published vessel") {
    constexpr Peer peer{29, 1};
    auto authority =
        std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {3}));
    const auto ready = std::get<pilot::Snapshot>(authority->grant(peer));
    // NOLINTNEXTLINE(bugprone-random-generator-seed) reproducible mutation corpus
    std::mt19937_64 random(24U);
    for (unsigned trial = 0; trial < 256; ++trial) {
        auto input = command(ready);
        input.lease.vessel = 6 + (random() % 1024);
        CHECK(authority->submit(peer, std::get<pilot::InputWire>(pilot::encode(input))) ==
              pilot::Receipt{ready.tick, input.sequence, pilot::Verdict::denied});
        input.lease = ready.lease;
        input.tick =
            Tick{trial == 0 ? std::numeric_limits<std::uint64_t>::max() : 3 + random() % 4096};
        CHECK(authority->submit(peer, std::get<pilot::InputWire>(pilot::encode(input))) ==
              pilot::Receipt{ready.tick, input.sequence, pilot::Verdict::wrong_tick});
    }
    CHECK(authority->snapshot() == ready);
    const auto advanced = std::get<server::PilotTick>(authority->step());
    const auto &snapshot = published(advanced);
    CHECK_FALSE(advanced.receipt);
    CHECK(snapshot.position_metres == ready.position_metres);
    CHECK(snapshot.applied_sequence == 0);
}

TEST_CASE("an old server instance cannot supply input even if tick and lease number repeat") {
    constexpr Peer peer{29, 1};
    auto old = std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {3}));
    auto restarted =
        std::get<std::unique_ptr<PilotAuthority>>(PilotAuthority::create({29, 5}, {4}));
    const auto stale = std::get<pilot::Snapshot>(old->grant(peer));
    const auto current = std::get<pilot::Snapshot>(restarted->grant(peer));
    REQUIRE(stale.tick == current.tick);
    REQUIRE(stale.lease.version == current.lease.version);
    const auto input = command(stale);
    CHECK(restarted->submit(peer, std::get<pilot::InputWire>(pilot::encode(input))) ==
          pilot::Receipt{current.tick, input.sequence, pilot::Verdict::denied});
    CHECK(restarted->snapshot() == current);
}

TEST_CASE("opt-in lookahead accepts reordered intent only for its own bounded tick") {
    constexpr Peer peer{29, 1};
    auto authority = std::get<std::unique_ptr<PilotAuthority>>(
        PilotAuthority::create({29, 5}, {3}, {}, server::InputWindow{3}));
    const auto ready = std::get<pilot::Snapshot>(authority->grant(peer));
    auto early = command(ready);
    auto late = early;
    late.tick.value += 2;
    late.sequence += 2;
    const auto send = [&](const pilot::Input &input) {
        return authority->submit(peer, std::get<pilot::InputWire>(pilot::encode(input)));
    };
    auto distant = late;
    ++distant.tick.value;
    ++distant.sequence;
    CHECK(send(distant) ==
          pilot::Receipt{ready.tick, distant.sequence, pilot::Verdict::wrong_tick});
    REQUIRE_FALSE(send(late));
    CHECK(send(late) == pilot::Receipt{ready.tick, late.sequence, pilot::Verdict::replay});
    CHECK_FALSE(send(early));
    auto collision = early;
    ++collision.sequence;
    CHECK(send(collision) == pilot::Receipt{ready.tick, collision.sequence, pilot::Verdict::busy});
    collision.tick.value++;
    collision.sequence += 2;
    CHECK(send(collision) ==
          pilot::Receipt{ready.tick, collision.sequence, pilot::Verdict::replay});
    CHECK(authority->snapshot() == ready);
    const auto applied_first = std::get<server::PilotTick>(authority->step());
    CHECK(applied_first.receipt ==
          pilot::Receipt{early.tick, early.sequence, pilot::Verdict::applied});
    const auto gap = std::get<server::PilotTick>(authority->step());
    CHECK_FALSE(gap.receipt);
    CHECK(published(gap).applied_sequence == early.sequence);
    const auto applied_last = std::get<server::PilotTick>(authority->step());
    CHECK(applied_last.receipt ==
          pilot::Receipt{late.tick, late.sequence, pilot::Verdict::applied});
    CHECK(published(applied_last).applied_sequence == late.sequence);
}

TEST_CASE("revocation clears the entire lookahead window before a new admission") {
    constexpr Peer old{29, 1}, replacement{29, 2};
    CHECK(std::get<Error>(PilotAuthority::create({29, 5}, {3}, {}, {0})) == Error::invalid);
    CHECK(std::get<Error>(PilotAuthority::create({29, 5}, {3}, {}, {17})) == Error::invalid);
    auto authority = std::get<std::unique_ptr<PilotAuthority>>(
        PilotAuthority::create({29, 5}, {3}, {}, {server::InputWindow::capacity}));
    const auto initial = std::get<pilot::Snapshot>(authority->grant(old));
    auto input = command(initial);
    for (std::size_t i = 0; i < server::InputWindow::capacity; ++i) {
        REQUIRE_FALSE(authority->submit(old, std::get<pilot::InputWire>(pilot::encode(input))));
        ++input.sequence;
        ++input.tick.value;
    }
    authority->revoke(old);
    const auto current = std::get<pilot::Snapshot>(authority->grant(replacement));
    CHECK(current.lease != initial.lease);
    input = command(initial);
    CHECK(authority->submit(replacement, std::get<pilot::InputWire>(pilot::encode(input))) ==
          pilot::Receipt{current.tick, input.sequence, pilot::Verdict::denied});
    for (std::size_t i = 0; i < server::InputWindow::capacity; ++i) {
        const auto advanced = std::get<server::PilotTick>(authority->step());
        CHECK_FALSE(advanced.receipt);
        CHECK(published(advanced).position_metres == initial.position_metres);
    }
}
