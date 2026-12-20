#include "effects/particles.hpp"
#include "physics/world.hpp"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <thread>
using namespace ngen;
using namespace ngen::physics;

TEST_CASE("opposed ship fields rebound and a forced ship cannot crush another into debris") {
    auto world = std::get<std::unique_ptr<World>>(World::create({}, {}, World::Contact::buffered));
    const auto a = std::get<BodyId>(
        world->add_box({.position_metres = {-5, 0, 0}}, {.velocity_mps = {100, 0, 0}}));
    const auto b = std::get<BodyId>(
        world->add_box({.position_metres = {5, 0, 0}}, {.velocity_mps = {-100, 0, 0}}));
    const auto position = [&](BodyId id) { return std::get<BodyState>(world->state(id)); };
    for (unsigned step = 0; step < 6; ++step) {
        REQUIRE(std::holds_alternative<Tick>(world->step()));
        REQUIRE(position(b).position_metres[0] - position(a).position_metres[0] > 2);
    }
    CHECK(position(a).velocity_mps[0] < 0);
    CHECK(position(b).velocity_mps[0] > 0);
    world = std::get<std::unique_ptr<World>>(World::create({}, {}, World::Contact::buffered));
    const auto pushed = std::get<BodyId>(world->add_box({}));
    const auto other = std::get<BodyId>(world->add_box({.position_metres = {3, 0, 0}}));
    REQUIRE(std::holds_alternative<BodyId>(
        world->add_box({.position_metres = {6, 0, 0}, .dynamic = false})));
    for (unsigned step = 0; step < 180; ++step) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(pushed, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
        CAPTURE(step);
        REQUIRE(position(other).position_metres[0] - position(pushed).position_metres[0] > 2);
        REQUIRE(position(other).position_metres[0] < 4);
    }
    CHECK(position(other).position_metres[0] > 3.8);
    CHECK(std::abs(position(pushed).velocity_mps[0]) < .3F);
}

TEST_CASE("a maintained ship pair retains active repulsion against a station",
          "[contact-restart]") {
    const physics::Box wall{.position_metres = {6, 0, 0}, .dynamic = false};
    auto world = std::get<std::unique_ptr<World>>(World::create({}, {}, World::Contact::buffered));
    const auto a = std::get<BodyId>(world->add_box({}));
    const auto b = std::get<BodyId>(world->add_box({.position_metres = {3, 0, 0}}));
    const auto obstacle = std::get<BodyId>(world->add_box(wall));
    const auto push = [](World &domain, BodyId ship) {
        REQUIRE(std::holds_alternative<std::monostate>(domain.apply(ship, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(domain.step()));
    };
    for (int i = 0; i < 180; ++i)
        push(*world, a);
    REQUIRE(std::get<bool>(world->in_contact(a, b)));
    REQUIRE(std::get<bool>(world->in_contact(b, obstacle)));
    auto resumed =
        std::get<std::unique_ptr<World>>(World::create({}, {180}, World::Contact::buffered));
    const auto x = std::get<BodyId>(resumed->add_box({}));
    const auto y = std::get<BodyId>(resumed->add_box({.position_metres = {3, 0, 0}}));
    const auto station = std::get<BodyId>(resumed->add_box(wall));
    std::array<unsigned char, 8192> bytes{};
    CHECK(std::get<Error>(world->save_solver(std::span{bytes}.first(1))) == Error::capacity);
    const auto used = std::get<std::size_t>(world->save_solver(bytes));
    const auto record = std::span{bytes}.first(used);
    REQUIRE(std::holds_alternative<std::monostate>(resumed->restore_trusted_solver(record)));
    CHECK(std::get<Error>(resumed->restore_trusted_solver(record)) == Error::invalid);
    CHECK(std::get<bool>(resumed->in_contact(x, y)));
    CHECK(std::get<bool>(resumed->in_contact(y, station)));
    const auto compare = [&](BodyId old, BodyId fresh) {
        const auto before = std::get<BodyState>(world->state(old));
        const auto after = std::get<BodyState>(resumed->state(fresh));
        REQUIRE(before.tick == after.tick);
        REQUIRE(before.position_metres == after.position_metres);
        REQUIRE(before.rotation_xyzw == after.rotation_xyzw);
        REQUIRE(before.velocity_mps == after.velocity_mps);
        REQUIRE(before.angular_velocity_rps == after.angular_velocity_rps);
    };
    for (int i = 0; i <= 120; ++i) {
        CAPTURE(i);
        compare(a, x);
        compare(b, y);
        if (i < 120) {
            push(*world, a);
            push(*resumed, x);
        }
    }
}

TEST_CASE("cosmetic particles follow a live physics frame without changing the hull trajectory",
          "[particles]") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto hull = std::get<BodyId>(world->add_box({}));
    const auto frame = std::get<coordinates::Frame>(world->frame());
    auto pool = std::get<effects::Particles>(effects::Particles::create(frame));
    REQUIRE(pool.emit({frame.stamp, {2, 0, 0}, {60, 0, 0}}, 16) ==
            Result<std::monostate>{std::monostate{}});
    for (unsigned tick = 1; tick <= 10; ++tick) {
        const auto current = std::get<coordinates::Frame>(world->frame());
        const double offset = tick % 2 ? 256 : 0;
        const auto shifted = world->rebase(current.stamp, {{{0, offset}, {}, {}}});
        REQUIRE(std::holds_alternative<coordinates::Frame>(shifted));
        REQUIRE(pool.rebase(std::get<coordinates::Frame>(shifted)) ==
                Result<std::monostate>{std::monostate{}});
        REQUIRE(world->step() == Result<Tick>{Tick{tick}});
        REQUIRE(pool.step() == Result<Tick>{Tick{tick}});
        const auto view = pool.snapshot();
        const auto body = std::get<BodyState>(world->state(hull));
        CHECK(view.frame.stamp == body.frame);
        REQUIRE(view.particles().size() == 1);
        CHECK(view.particles().front().position_metres[0] - body.position_metres[0] == 2.0 + tick);
        CHECK(body.position_metres[0] == -offset);
        CHECK(body.velocity_mps == std::array<float, 3>{});
    }
}

TEST_CASE("origin transfer moves all live bodies together without consuming a tick", "[rebase]") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto moving = std::get<BodyId>(world->add_box({}));
    const auto fixed = std::get<BodyId>(world->add_box(Box{{1, 1, 1}, {10, 0, 0}, 1000, false}));
    const auto old_frame = std::get<coordinates::Frame>(world->frame());
    REQUIRE(std::holds_alternative<std::monostate>(world->apply(moving, {6000, 0, 0})));
    const auto changed = world->rebase(old_frame.stamp, {{{0, 128}, {0, -64}, {0, 0}}});
    REQUIRE(std::holds_alternative<coordinates::Frame>(changed));
    const auto &stamp = std::get<coordinates::Frame>(changed).stamp;
    CHECK(stamp == coordinates::FrameStamp{moving.world, old_frame.stamp.epoch + 1, {0}});
    CHECK(std::get<BodyState>(world->state(moving)).position_metres ==
          std::array{-128.0, 64.0, 0.0});
    CHECK(std::get<BodyState>(world->state(fixed)).position_metres ==
          std::array{-118.0, 64.0, 0.0});
    CHECK(std::get<BodyState>(world->state(fixed)).frame == stamp);
    REQUIRE(world->step() == Result<Tick>{Tick{1}});
    CHECK(std::get<BodyState>(world->state(moving)).velocity_mps[0] ==
          Catch::Approx(0.1).margin(1e-6));
}

TEST_CASE("two capped hull sections reach the end of a one kilometre rigid body", "[rebase]") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto wall = std::get<BodyId>(world->add_box(Box{{1, 60, 60}, {}, 1000, false}));
    const auto long_box = world->add_box(Box{{500, 50, 50}, {-500.99, 0, 0}});
    REQUIRE(long_box == Result<BodyId>{Error::invalid});
    const auto hull =
        std::get<BodyId>(world->add_two_section_hull(Box{{250, 50, 50}, {-500.99, 0, 0}}));
    REQUIRE(std::holds_alternative<Tick>(world->step()));
    CHECK(world->in_contact(hull, wall) == Result<bool>{true});
    CHECK(std::get<BodyState>(world->state(hull)).mass_kg == 1000);
}

TEST_CASE("native center tether remains active after translating its domain", "[rebase]") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto lhs = std::get<BodyId>(world->add_box({}));
    const auto rhs = std::get<BodyId>(world->add_box(Box{{1, 1, 1}, {10, 0, 0}}));
    REQUIRE(std::holds_alternative<std::monostate>(world->constrain_distance(lhs, rhs, 10)));
    const auto before = std::get<coordinates::Frame>(world->frame());
    REQUIRE(std::holds_alternative<coordinates::Frame>(
        world->rebase(before.stamp, {{{0, 128}, {}, {}}})));
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(rhs, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto left = std::get<BodyState>(world->state(lhs));
    const auto right = std::get<BodyState>(world->state(rhs));
    CHECK(left.velocity_mps[0] > 2.5F);
    CHECK(right.position_metres[0] - left.position_metres[0] == Catch::Approx(10).margin(.002));
}

TEST_CASE("rejected origin transfers are atomic and leave snapshots stamped", "[rebase]") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto first = std::get<BodyId>(world->add_box({}));
    const auto last = std::get<BodyId>(world->add_box(Box{{1, 1, 1}, {8191, 0, 0}, 1000, false}));
    const auto before = std::get<coordinates::Frame>(world->frame());
    const auto first_before = std::get<BodyState>(world->state(first));
    const auto last_before = std::get<BodyState>(world->state(last));
    const coordinates::Position outside{{{0, -2}, {}, {}}};
    auto error = [](const Result<coordinates::Frame> &result) {
        REQUIRE(std::holds_alternative<Error>(result));
        return std::get<Error>(result);
    };
    CHECK(error(world->rebase(before.stamp, outside)) == Error::invalid);
    CHECK(error(world->rebase(before.stamp, before.origin)) == Error::invalid);
    CHECK(error(world->rebase(before.stamp, {{{0, 0x1p31}, {}, {}}})) == Error::invalid);
    const auto after = std::get<coordinates::Frame>(world->frame());
    CHECK(after.stamp == before.stamp);
    CHECK(after.origin == before.origin);
    CHECK(std::get<BodyState>(world->state(first)).position_metres == first_before.position_metres);
    CHECK(std::get<BodyState>(world->state(last)).position_metres == last_before.position_metres);
    REQUIRE(world->step() == Result<Tick>{Tick{1}});
    CHECK(error(world->rebase(before.stamp, {{{0, 1}, {}, {}}})) == Error::stale);
    const auto current = std::get<coordinates::Frame>(world->frame());
    bool off_owner_rejected = false;
    std::thread worker([&] {
        const auto result = world->rebase(current.stamp, {{{0, 1}, {}, {}}});
        const auto *failure = std::get_if<Error>(&result);
        off_owner_rejected = failure && *failure == Error::order;
    });
    worker.join();
    REQUIRE(off_owner_rejected);
    REQUIRE(std::holds_alternative<coordinates::Frame>(
        world->rebase(current.stamp, {{{0, 1}, {}, {}}})));
    CHECK(error(world->rebase(current.stamp, {{{0, 2}, {}, {}}})) == Error::stale);
    CHECK(first_before.frame == before.stamp);
}

namespace {
constexpr std::int64_t distant_cell = 145'000'000'000;
constexpr coordinates::Position dock_origin{{{distant_cell, 0x1p31 - 2048}, {}, {}}};
constexpr coordinates::Position shifted_origin{{{distant_cell + 1, -0x1p31 + 2048}, {}, {}}};
constexpr double rebase_tolerance = .002;
constexpr unsigned transfer_count = 10'000;
struct DockingFixture {
    std::unique_ptr<World> world;
    BodyId hull, follower, dock;
};

DockingFixture approach(float length) {
    auto world = std::get<std::unique_ptr<World>>(World::create(dock_origin));
    const auto half = length / 2;
    const auto head = -static_cast<double>(half) - 3;
    const auto hull = std::get<BodyId>(
        length == 1000 ? world->add_two_section_hull(Box{{250, 50, 50}, {head, 0, 0}})
                       : world->add_box(Box{{half, half, half}, {head, 0, 0}}));
    const auto rest = half + 10;
    const auto follower = std::get<BodyId>(world->add_box(Box{{5, 5, 5}, {head - rest, 0, 0}}));
    const auto dock = std::get<BodyId>(world->add_box(Box{{1, 60, 60}, {}, 1000, false}));
    REQUIRE(
        std::holds_alternative<std::monostate>(world->constrain_distance(follower, hull, rest)));
    return {std::move(world), hull, follower, dock};
}

void push_and_step(const DockingFixture &fixture, unsigned tick) {
    REQUIRE(
        std::holds_alternative<std::monostate>(fixture.world->apply(fixture.hull, {6000, 0, 0})));
    REQUIRE(fixture.world->step() == Result<Tick>{Tick{tick}});
}

double separation(const BodyState &a, const BodyState &b) {
    return std::hypot(a.position_metres[0] - b.position_metres[0],
                      a.position_metres[1] - b.position_metres[1],
                      a.position_metres[2] - b.position_metres[2]);
}

double position_difference(const BodyState &base, const BodyState &moved, double offset) {
    return std::hypot(base.position_metres[0] - (moved.position_metres[0] + offset),
                      base.position_metres[1] - moved.position_metres[1],
                      base.position_metres[2] - moved.position_metres[2]);
}

double speed_difference(const BodyState &base, const BodyState &moved) {
    return std::hypot(static_cast<double>(base.velocity_mps[0]) - moved.velocity_mps[0],
                      static_cast<double>(base.velocity_mps[1]) - moved.velocity_mps[1],
                      static_cast<double>(base.velocity_mps[2]) - moved.velocity_mps[2]);
}
} // namespace

TEST_CASE("a local domain starts at a canonical split origin without moving any body", "[rebase]") {
    const auto noncanonical = World::create({{{distant_cell, 0x1p31}, {}, {}}});
    REQUIRE(std::holds_alternative<Error>(noncanonical));
    CHECK(std::get<Error>(noncanonical) == Error::invalid);
    auto world = std::get<std::unique_ptr<World>>(World::create(dock_origin));
    CHECK(std::get<coordinates::Frame>(world->frame()).origin == dock_origin);
    const auto id = std::get<BodyId>(world->add_box({}));
    CHECK(std::get<BodyState>(world->state(id)).position_metres == std::array<double, 3>{});
}

TEST_CASE("ten thousand live transfers keep contacts constraints and world trajectories",
          "[rebase]") {
    for (const auto length : {10.0F, 100.0F, 1000.0F}) {
        const auto baseline = approach(length);
        const auto shifting = approach(length);
        const auto initial = std::get<coordinates::Frame>(shifting.world->frame());
        auto stamp = initial.stamp;
        unsigned touching = 0;
        double position_error = 0, velocity_error = 0, length_error = 0;
        for (unsigned i = 1; i <= transfer_count; ++i) {
            const bool across_cell = i % 2 != 0;
            const double offset = across_cell ? 4096.0 : 0.0;
            const auto translated =
                shifting.world->rebase(stamp, across_cell ? shifted_origin : dock_origin);
            REQUIRE(std::holds_alternative<coordinates::Frame>(translated));
            const auto &moved = std::get<coordinates::Frame>(translated);
            REQUIRE(moved.stamp.tick == stamp.tick);
            REQUIRE(moved.stamp.epoch == initial.stamp.epoch + i);
            push_and_step(baseline, i);
            push_and_step(shifting, i);
            const auto ref_hull = std::get<BodyState>(baseline.world->state(baseline.hull));
            const auto ref_follower = std::get<BodyState>(baseline.world->state(baseline.follower));
            const auto hull = std::get<BodyState>(shifting.world->state(shifting.hull));
            const auto follower = std::get<BodyState>(shifting.world->state(shifting.follower));
            const auto dock = std::get<BodyState>(shifting.world->state(shifting.dock));
            stamp = hull.frame;
            REQUIRE(stamp ==
                    coordinates::FrameStamp{initial.stamp.id, initial.stamp.epoch + i, {i}});
            REQUIRE(follower.frame == stamp);
            REQUIRE(dock.frame == stamp);
            REQUIRE(dock.position_metres == std::array{-offset, 0.0, 0.0});
            const auto contact =
                std::get<bool>(baseline.world->in_contact(baseline.hull, baseline.dock));
            REQUIRE(shifting.world->in_contact(shifting.hull, shifting.dock) ==
                    Result<bool>{contact});
            if (contact)
                ++touching;
            const auto position = std::max(position_difference(ref_hull, hull, offset),
                                           position_difference(ref_follower, follower, offset));
            const auto speed = std::max(speed_difference(ref_hull, hull),
                                        speed_difference(ref_follower, follower));
            const auto linkage =
                std::abs(separation(hull, follower) - separation(ref_hull, ref_follower));
            CAPTURE(length, i, position, speed, linkage);
            REQUIRE(std::isfinite(position));
            REQUIRE(std::isfinite(speed));
            REQUIRE(std::isfinite(linkage));
            REQUIRE(position <= rebase_tolerance);
            REQUIRE(speed <= rebase_tolerance);
            REQUIRE(linkage <= rebase_tolerance);
            position_error = std::max(position_error, position);
            velocity_error = std::max(velocity_error, speed);
            length_error = std::max(length_error, linkage);
        }
        CHECK(touching > transfer_count / 2);
        CHECK(touching < transfer_count);
        const auto final = std::get<BodyState>(shifting.world->state(shifting.hull));
        CHECK(std::abs(final.velocity_mps[0]) < .002F);
        std::printf("M4-B %.0f m: %u transfers, %u contact ticks; max %.9g m position, "
                    "%.9g m/s velocity, %.9g m tether difference\n",
                    static_cast<double>(length), transfer_count, touching, position_error,
                    velocity_error, length_error);
    }
}

TEST_CASE("a fixed-step local hull accelerates from force divided by its declared mass") {
    auto created = World::create();
    REQUIRE(std::holds_alternative<std::unique_ptr<World>>(created));
    auto world = std::get<std::unique_ptr<World>>(std::move(created));
    const auto admitted = world->add_box(Box{{2, 1, 1}, {}, 1000});
    REQUIRE(std::holds_alternative<BodyId>(admitted));
    const auto id = std::get<BodyId>(admitted);
    const auto before = std::get<BodyState>(world->state(id));
    for (unsigned tick = 0; tick < World::ticks_per_second; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto after = std::get<BodyState>(world->state(id));
    REQUIRE(after.tick == Tick{60});
    REQUIRE(after.velocity_mps[0] == Catch::Approx(6).margin(1e-4));
    REQUIRE(after.velocity_mps[1] == 0);
    REQUIRE(after.velocity_mps[2] == 0);
    REQUIRE(after.position_metres[0] == Catch::Approx(3.05).margin(1e-4));
    REQUIRE(before.position_metres[0] == 0);
    REQUIRE(before.velocity_mps[0] == 0);
}

TEST_CASE("published local positions retain sub-millimetre offsets through the physics adapter") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const std::array<double, 3> position{4096.001, -4096.003, .00025};
    const auto id = std::get<BodyId>(world->add_box(Box{{1, 1, 1}, position, 1000}));
    for (unsigned tick = 0; tick < 60; ++tick)
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    const auto state = std::get<BodyState>(world->state(id));
    for (std::size_t axis = 0; axis < position.size(); ++axis)
        REQUIRE(std::abs(state.position_metres[axis] - position[axis]) < 1e-8);
}

TEST_CASE("changing co-moving hull mass preserves velocity and changes subsequent acceleration") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box(Box{{2, 1, 1}, {}, 1000}));
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto before = std::get<BodyState>(world->state(id));
    REQUIRE(std::holds_alternative<std::monostate>(world->set_mass(id, 2000)));
    REQUIRE(std::get<BodyState>(world->state(id)).velocity_mps == before.velocity_mps);
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto after = std::get<BodyState>(world->state(id));
    REQUIRE(after.velocity_mps[0] == Catch::Approx(9).margin(1e-4));
    REQUIRE(after.mass_kg == 2000);
    REQUIRE(before.mass_kg == 1000);
}

TEST_CASE("released thrust coasts and an opposing physical force brakes without a velocity reset") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box(Box{{2, 1, 1}, {}, 1000}));
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto released = std::get<BodyState>(world->state(id));
    for (unsigned tick = 0; tick < 600; ++tick)
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    const auto coasted = std::get<BodyState>(world->state(id));
    REQUIRE(coasted.velocity_mps[0] == Catch::Approx(released.velocity_mps[0]).margin(1e-5));
    REQUIRE(coasted.position_metres[0] - released.position_metres[0] ==
            Catch::Approx(60).margin(1e-3));
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {-6000, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto braked = std::get<BodyState>(world->state(id));
    REQUIRE(braked.velocity_mps[0] == Catch::Approx(0).margin(1e-4));
    REQUIRE(braked.position_metres[0] > coasted.position_metres[0] + 2.9);
}

TEST_CASE("a bounded local static obstacle stops a driven rigid hull") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto wall = world->add_box(Box{{.5F, 10, 10}, {}, 1000, false});
    REQUIRE(std::holds_alternative<BodyId>(wall));
    const auto id = std::get<BodyId>(world->add_box(Box{{.5F, .5F, .5F}, {-5, 0, 0}, 1}));
    for (unsigned tick = 0; tick < 240; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto state = std::get<BodyState>(world->state(id));
    REQUIRE(state.position_metres[0] <= -.95);
    REQUIRE(std::abs(state.velocity_mps[0]) < .01F);
    REQUIRE(std::get<BodyState>(world->state(std::get<BodyId>(wall))).position_metres[0] == 0);
}

TEST_CASE("a hull rotates from torque and shape inertia without translational acceleration") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box(Box{{2, 1, 1}, {}, 1000}));
    for (unsigned tick = 0; tick < 60; ++tick) {
        REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {}, {2000.0F / 3, 0, 0})));
        REQUIRE(std::holds_alternative<Tick>(world->step()));
    }
    const auto state = std::get<BodyState>(world->state(id));
    REQUIRE(state.angular_velocity_rps[0] == Catch::Approx(1).margin(1e-4));
    REQUIRE(state.angular_velocity_rps[1] == Catch::Approx(0).margin(1e-6));
    REQUIRE(state.angular_velocity_rps[2] == Catch::Approx(0).margin(1e-6));
    REQUIRE(state.velocity_mps == std::array<float, 3>{});
    REQUIRE(state.rotation_xyzw[0] > .2F);
    REQUIRE(state.rotation_xyzw[3] < 1);
}

TEST_CASE(
    "physics rejects nonfinite inputs foreign handles and off-owner access without mutation") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    auto other = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box({}));
    const auto foreign = std::get<BodyId>(other->add_box({}));
    const auto before = std::get<BodyState>(world->state(id));
    for (const auto invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                               std::numeric_limits<double>::quiet_NaN()}) {
        REQUIRE(std::get<Error>(world->set_mass(id, invalid)) == Error::invalid);
        auto box = Box{};
        box.mass_kg = invalid;
        REQUIRE(std::get<Error>(world->add_box(box)) == Error::invalid);
    }
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(std::get<Error>(world->apply(id, {nan, 0, 0})) == Error::invalid);
    REQUIRE(std::get<Error>(world->apply(id, {}, {0, nan, 0})) == Error::invalid);
    REQUIRE(std::get<Error>(world->apply(foreign, {1, 0, 0})) == Error::stale);
    auto stale = id;
    ++stale.generation;
    REQUIRE(std::get<Error>(world->state(stale)) == Error::stale);
    bool off_owner_rejected = false;
    std::thread worker([&] {
        const auto state = world->state(id);
        off_owner_rejected =
            std::holds_alternative<Error>(state) && std::get<Error>(state) == Error::order;
    });
    worker.join();
    REQUIRE(off_owner_rejected);
    const auto after = std::get<BodyState>(world->state(id));
    REQUIRE(after.tick == before.tick);
    REQUIRE(after.position_metres == before.position_metres);
    REQUIRE(after.velocity_mps == before.velocity_mps);
    REQUIRE(after.mass_kg == before.mass_kg);
    REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
    REQUIRE(std::holds_alternative<Tick>(world->step()));
    REQUIRE(std::get<BodyState>(world->state(id)).velocity_mps[0] ==
            Catch::Approx(.1).margin(1e-6));
}

TEST_CASE("a sweep chooses the nearest wall regardless of insertion order", "[fleet][sweep]") {
    for (const bool reverse : {false, true}) {
        auto world = std::get<std::unique_ptr<World>>(World::create());
        for (int i = 0; i < 4; ++i) {
            const auto x = .5 + .3 * (reverse ? 3 - i : i);
            REQUIRE(std::holds_alternative<BodyId>(
                world->add_box({{.1F, 1, 1}, {x, 0, 0}, 1000, false})));
        }
        const auto hull =
            std::get<BodyId>(world->add_box({{.1F, .1F, .1F}}, {.velocity_mps = {100, 0, 0}}));
        REQUIRE(world->step() == Result<Tick>{Tick{1}});
        const auto stopped = std::get<BodyState>(world->state(hull));
        CHECK(stopped.position_metres[0] == Catch::Approx(.3).margin(.03));
        CHECK(std::abs(stopped.velocity_mps[0]) < .01F);
    }
}

TEST_CASE("fleet sweeps still stop at a thin wall and a moving neighbour in one tick",
          "[fleet][sweep]") {
    for (const auto limit : {World::body_capacity, World::max_body_capacity}) {
        CAPTURE(limit);
        auto world = std::get<std::unique_ptr<World>>(
            World::create({}, {}, World::Contact::buffered, limit));
        const auto moving = [&](double x, double y, float speed) {
            return std::get<BodyId>(
                world->add_box({{.1F, .1F, .1F}, {x, y, 0}}, {.velocity_mps = {speed, 0, 0}}));
        };
        const auto first = moving(-1, 0, 100);
        const auto left = moving(-1, 4, 100);
        const auto right = moving(1, 4, -100);
        const auto wall = std::get<BodyId>(world->add_box({{.1F, 1, 1}, {}, 1000, false}));
        REQUIRE(world->step() == Result<Tick>{Tick{1}});
        const auto state = [&](BodyId id) { return std::get<BodyState>(world->state(id)); };
        CHECK(state(first).position_metres[0] < -.2);
        CHECK(state(first).velocity_mps[0] < 0);
        CHECK(state(wall).position_metres[0] == 0);
        CHECK(state(right).position_metres[0] - state(left).position_metres[0] > .2);
        CHECK(state(left).velocity_mps[0] < 0);
        CHECK(state(right).velocity_mps[0] > 0);
    }
}

TEST_CASE("one buffered domain keeps a thousand hulls and five thousand obstructions live",
          "[fleet]") {
    constexpr auto field = World::Contact::buffered;
    REQUIRE(std::get<Error>(World::create({}, {}, field, 0)) == Error::invalid);
    REQUIRE(std::get<Error>(World::create({}, {}, field, 6001)) == Error::invalid);
    auto world = std::get<std::unique_ptr<World>>(World::create({}, {}, field, 6000));
    BodyId first{}, last{};
    for (unsigned i = 0; i < 6000; ++i) {
        CAPTURE(i);
        const auto row = i / 100;
        const auto body = world->add_box(
            {.position_metres = {4.0 * (i % 100), 4.0 * row, 0}, .dynamic = i < 1000});
        REQUIRE(std::holds_alternative<BodyId>(body));
        if (!i)
            first = std::get<BodyId>(body);
        last = std::get<BodyId>(body);
    }
    REQUIRE(world->add_clear_box({.position_metres = {500, 0, 0}}) ==
            Result<BodyId>{Error::capacity});
    REQUIRE(world->add_box({.dynamic = false}) == Result<BodyId>{Error::capacity});
    REQUIRE(world->step() == Result<Tick>{Tick{1}});
    const auto frame = std::get<coordinates::Frame>(world->frame());
    REQUIRE(
        std::holds_alternative<coordinates::Frame>(world->rebase(frame.stamp, {{{0, 8}, {}, {}}})));
    CHECK(std::get<BodyState>(world->state(first)).position_metres[0] == -8);
    CHECK(std::get<BodyState>(world->state(last)).position_metres[0] == 388);
}

TEST_CASE("a larger fleet domain does not raise the distance constraint budget", "[fleet]") {
    auto world = std::get<std::unique_ptr<World>>(
        World::create({}, {}, World::Contact::buffered, World::max_body_capacity));
    auto previous = std::get<BodyId>(world->add_box({}));
    for (unsigned i = 1; i <= 128; ++i) {
        const auto body = std::get<BodyId>(world->add_box({.position_metres = {4.0 * i, 0, 0}}));
        REQUIRE(
            std::holds_alternative<std::monostate>(world->constrain_distance(previous, body, 4)));
        previous = body;
    }
    const auto extra = std::get<BodyId>(world->add_box({.position_metres = {516, 0, 0}}));
    REQUIRE(world->constrain_distance(previous, extra, 4) ==
            Result<std::monostate>{Error::capacity});
    CHECK(world->retire(extra) == Result<std::monostate>{std::monostate{}});
    CHECK(world->retire(previous) == Result<std::monostate>{Error::busy});
    CHECK(world->step() == Result<Tick>{Tick{1}});
}

TEST_CASE("a lost hull gives its slot but not its identity to the next ship", "[fleet]") {
    auto world =
        std::get<std::unique_ptr<World>>(World::create({}, {}, World::Contact::buffered, 2));
    const auto wall =
        std::get<BodyId>(world->add_box({.position_metres = {10, 0, 0}, .dynamic = false}));
    const auto lost = std::get<BodyId>(world->add_box({}));
    REQUIRE(std::holds_alternative<std::monostate>(world->apply(lost, {1000, 0, 0})));
    CHECK(world->retire(wall) == Result<std::monostate>{Error::invalid});
    REQUIRE(world->retire(lost) == Result<std::monostate>{std::monostate{}});
    REQUIRE(world->retire(lost) == Result<std::monostate>{Error::stale});
    const auto entry = world->add_box({.position_metres = {-10, 0, 0}});
    REQUIRE(std::holds_alternative<BodyId>(entry));
    const auto fresh = std::get<BodyId>(entry);
    CHECK(fresh.slot == lost.slot);
    CHECK(fresh.generation > lost.generation);
    CHECK(world->apply(lost, {500, 0, 0}) == Result<std::monostate>{Error::stale});
    REQUIRE(world->step() == Result<Tick>{Tick{1}});
    CHECK(std::get<BodyState>(world->state(fresh)).velocity_mps[0] == 0);
    CHECK(std::get<BodyState>(world->state(wall)).position_metres[0] == 10);
    REQUIRE(std::holds_alternative<std::monostate>(world->constrain_distance(fresh, wall, 20)));
    CHECK(world->retire(fresh) == Result<std::monostate>{Error::busy});
}

TEST_CASE("a one-sided replacement cannot enter a rotated neighbour's buffered hull", "[fleet]") {
    auto world =
        std::get<std::unique_ptr<World>>(World::create({}, {}, World::Contact::buffered, 3));
    const Box entry{{6, 3, 3}, {}, 12000};
    REQUIRE(std::holds_alternative<BodyId>(
        world->add_box({.position_metres = {-12, 0, 0}, .dynamic = false})));
    const auto lost = std::get<BodyId>(world->add_box({{6, 3, 3}, {-4, 0, 0}, 12000}));
    // The centers clear 12.16 m, but rotation brings the survivor's corner inside the entry.
    const auto survivor = std::get<BodyId>(
        world->add_box({{6, 3, 3}, {12.5, 0, 0}, 12000}, {{0, 0, .258819F, .965926F}}));
    REQUIRE(world->step() == Result<Tick>{Tick{1}});
    REQUIRE(world->retire(lost) == Result<std::monostate>{std::monostate{}});
    REQUIRE(world->add_clear_box(entry) == Result<BodyId>{Error::busy});
    REQUIRE(std::holds_alternative<BodyState>(world->state(survivor)));
    CHECK(world->add_clear_box({{6, 3, 3}, {-4.95, 0, 0}, 12000}) == Result<BodyId>{Error::busy});
    const auto fresh = std::get<BodyId>(world->add_clear_box({{6, 3, 3}, {-2, 0, 0}, 12000}));
    CHECK(fresh.slot == lost.slot);
    CHECK(fresh.generation == lost.generation + 1);
}

TEST_CASE("local body capacity rejects excess admission without replacing existing bodies") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    std::array<BodyId, World::body_capacity> ids{};
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto admitted =
            world->add_box(Box{{1, 1, 1}, {4.0 * static_cast<double>(i), 0, 0}, 1000, false});
        REQUIRE(std::holds_alternative<BodyId>(admitted));
        ids[i] = std::get<BodyId>(admitted);
    }
    REQUIRE(std::get<Error>(world->add_box({})) == Error::capacity);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto state = std::get<BodyState>(world->state(ids[i]));
        REQUIRE(state.position_metres[0] == 4.0 * static_cast<double>(i));
        REQUIRE(std::get<Error>(world->apply(ids[i], {1, 0, 0})) == Error::invalid);
    }
    REQUIRE(std::holds_alternative<Tick>(world->step()));
}

TEST_CASE("unsupported impulses are rejected before the native velocity clamps can lose force") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box(Box{{2, 1, 1}, {}, 1000}));
    const auto force = world->apply(id, {4e7F, 0, 0});
    REQUIRE(std::holds_alternative<Error>(force));
    REQUIRE(std::get<Error>(force) == Error::invalid);
    const auto torque = world->apply(id, {}, {1e12F, 0, 0});
    REQUIRE(std::holds_alternative<Error>(torque));
    REQUIRE(std::get<Error>(torque) == Error::invalid);
    REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {6000, 0, 0})));
    REQUIRE(std::holds_alternative<Tick>(world->step()));
    const auto state = std::get<BodyState>(world->state(id));
    REQUIRE(state.velocity_mps[0] == Catch::Approx(.1).margin(1e-6));
    REQUIRE(state.angular_velocity_rps == std::array<float, 3>{});
}

TEST_CASE(
    "invalid box extents fail admission before shape construction without consuming capacity") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    for (std::size_t axis = 0; axis < 3; ++axis)
        for (const auto invalid : {0.0F, -.1F, 257.0F, std::numeric_limits<float>::infinity(),
                                   std::numeric_limits<float>::quiet_NaN()}) {
            auto description = Box{};
            description.half_extent_metres[axis] = invalid;
            const auto result = world->add_box(description);
            REQUIRE(std::holds_alternative<Error>(result));
            REQUIRE(std::get<Error>(result) == Error::invalid);
        }
    REQUIRE(std::holds_alternative<BodyId>(world->add_box({})));
    REQUIRE(std::holds_alternative<Tick>(world->step()));
}

TEST_CASE("a mass change cannot make already accepted force exceed the native motion envelope") {
    auto world = std::get<std::unique_ptr<World>>(World::create());
    const auto id = std::get<BodyId>(world->add_box(Box{{2, 1, 1}, {}, 1000}));
    REQUIRE(std::holds_alternative<std::monostate>(world->apply(id, {60000, 0, 0})));
    const auto changed = world->set_mass(id, 1);
    REQUIRE(std::holds_alternative<Error>(changed));
    REQUIRE(std::get<Error>(changed) == Error::invalid);
    REQUIRE(std::get<BodyState>(world->state(id)).mass_kg == 1000);
    REQUIRE(std::holds_alternative<Tick>(world->step()));
    REQUIRE(std::get<BodyState>(world->state(id)).velocity_mps[0] == Catch::Approx(1).margin(1e-5));
}
