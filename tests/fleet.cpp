#include "fleet/scenario.hpp"
#include <catch2/catch_test_macros.hpp>
#include <iomanip>
#include <iostream>
#include <memory>
#include <span>
#include <thread>

using namespace ngen::fleet;

TEST_CASE("one contact domain contains both mixed fleets and all additional bodies", "[fleet]") {
    const auto scene = std::make_unique<Scenario>(Density::dense);
    const auto &total = scene->totals();
    REQUIRE(total.primaries == 200);
    REQUIRE(total.fighters == 800);
    REQUIRE(total.statics == 5000);
    const auto first = scene->state(0);
    std::array<unsigned, 4> counts{};
    for (std::size_t i = 0; i < 1000; ++i) {
        const auto body = scene->state(i);
        REQUIRE(body.id.world == first.id.world);
        REQUIRE(body.id.slot == i);
        if (body.mass_kg == 12000)
            ++counts[0];
        else if (body.mass_kg == 40000)
            ++counts[1];
        else if (body.mass_kg == 160000)
            ++counts[2];
        else if (body.mass_kg == 1000)
            ++counts[3];
    }
    CHECK(counts == std::array<unsigned, 4>{120, 60, 20, 800});
}

TEST_CASE("owner and identity errors take precedence over fleet saturation",
          "[fleet][saturation][order]") {
    const auto scene = std::make_unique<Scenario>(Density::sparse);
    const auto source = scene->state(1).id;
    using Result = ngen::Result<std::monostate>;
    Result shot, observer;
    std::jthread peer([&] {
        shot = scene->fire(source);
        observer = scene->observe(source);
    });
    peer.join();
    CHECK(shot == Result{ngen::Error::order});
    CHECK(observer == Result{ngen::Error::order});
    auto foreign = source;
    ++foreign.world;
    CHECK(scene->fire(foreign) == Result{ngen::Error::stale});
    CHECK(scene->observe(foreign) == Result{ngen::Error::stale});
    CHECK(scene->observe(scene->state(ships).id) == Result{ngen::Error::invalid});
}

TEST_CASE("an oversized cell or threat set cannot consume a fleet view tick",
          "[fleet][saturation]") {
    namespace rep = ngen::net::replication;
    std::array<rep::Candidate, 65> cell{};
    for (std::size_t i = 0; i < cell.size(); ++i)
        cell[i].id = i + 1;
    rep::Sender sender({1, 90000, view_bytes});
    rep::Receiver receiver(1);
    const ngen::Tick tick{15};
    REQUIRE(std::get<ngen::Error>(sender.publish(tick, cell)) == ngen::Error::capacity);
    const auto admitted = std::span{cell}.first(64);
    for (auto index : {61U, 62U, 63U})
        cell[index].immediate_threat = true;
    REQUIRE(std::get<ngen::Error>(sender.publish(tick, admitted)) == ngen::Error::capacity);
    cell[61].immediate_threat = false;
    const auto frame = std::get<rep::Frame>(sender.publish(tick, admitted));
    REQUIRE(frame.bytes().size() == 92);
    REQUIRE(std::get<rep::Feedback>(receiver.apply(frame.bytes())).response ==
            rep::Response::applied);
    const auto view = receiver.view();
    REQUIRE(view.count == 3);
    CHECK(view.items[0].id == 1);
    CHECK(view.items[1].id == 63);
    CHECK(view.items[2].id == 64);
}

TEST_CASE("an unsupported contact pile closes its world without publishing a partial tick",
          "[fleet][saturation][pile]") {
    using namespace ngen;
    using namespace ngen::physics;
    // Separate destructive probe: more than 8192 candidate pairs and 4096 contacts.
    auto world = std::get<std::unique_ptr<World>>(
        World::create({}, {}, World::Contact::buffered, craft + obstacles));
    for (int i = 0; i < 132; ++i)
        REQUIRE(std::holds_alternative<BodyId>(world->add_box({})));
    REQUIRE(world->step() == Result<Tick>{Error::capacity});
    CHECK(std::get<Error>(world->frame()) == Error::closed);
    CHECK(world->step() == Result<Tick>{Error::closed});
    CHECK(world->add_box({}) == Result<BodyId>{Error::closed});
}

TEST_CASE("a free shot stays with its pilot and the remaining shots drain exactly once",
          "[fleet][saturation]") {
    const auto scene = std::make_unique<Scenario>(Density::dense);
    scene->step(Scenario::Refill::hold);
    const auto resolved = scene->totals().hits;
    REQUIRE(resolved > 0);
    REQUIRE(scene->totals().live_pulses == 10000 - resolved);
    std::size_t free{}, full{};
    for (std::size_t slot = 0; slot < craft; ++slot) {
        if (scene->activity(slot).absorbed)
            free = slot ^ 2U;
        else
            full = slot ^ 2U;
    }
    const auto source = scene->state(free).id;
    CHECK(scene->fire(scene->state(full).id) ==
          ngen::Result<std::monostate>{ngen::Error::capacity});
    REQUIRE(std::holds_alternative<std::monostate>(scene->fire(source)));
    CHECK(scene->fire(source) == ngen::Result<std::monostate>{ngen::Error::capacity});
    CHECK(scene->activity(free).launches == 11);
    for (unsigned i = 0; i < region_hz; ++i)
        scene->step(Scenario::Refill::hold);
    CHECK(scene->totals().live_pulses == 0);
    CHECK(scene->totals().hits == 10001);
    CHECK(scene->totals().misses == 0);
}

TEST_CASE("excess fire and observers do not change either fleet under pressure",
          "[fleet][saturation]") {
    for (auto density : {Density::sparse, Density::dense}) {
        const auto control = std::make_unique<Scenario>(density);
        const auto scene = std::make_unique<Scenario>(density);
        for (unsigned step = 0; step < 2 * region_hz; ++step) {
            for (std::size_t i = 0; i < craft; ++i) {
                const auto source = scene->state(i).id;
                REQUIRE(scene->fire(source) == ngen::Result<std::monostate>{ngen::Error::capacity});
            }
            REQUIRE(scene->observe(scene->state(1).id) ==
                    ngen::Result<std::monostate>{ngen::Error::capacity});
            control->step();
            scene->step();
            REQUIRE(scene->totals() == control->totals());
        }
        for (std::size_t i = 0; i < craft; ++i) {
            REQUIRE(scene->activity(i) == control->activity(i));
            REQUIRE(scene->state(i).position_metres == control->state(i).position_metres);
        }
        for (unsigned step = 0; step < region_hz; ++step)
            scene->step(Scenario::Refill::hold);
        CHECK(scene->totals().live_pulses == 0);
        CHECK(scene->totals().hits + scene->totals().misses == 30000);
    }
}

TEST_CASE("active pulse slots resolve once and refill for every fitted craft", "[fleet]") {
    const auto scene = std::make_unique<Scenario>(Density::sparse);
    REQUIRE(scene->totals().live_pulses == 10000);
    for (int step = 0; step < 30; ++step) {
        scene->step();
        REQUIRE(scene->totals().live_pulses == 10000);
    }
    const auto &total = scene->totals();
    CHECK(total.sweeps == 600000);
    CHECK(total.hits + total.misses == 10000);
    CHECK(total.hits > 0);
    CHECK(total.misses > 0);
    for (std::size_t slot = 0; slot < 1000; ++slot) {
        REQUIRE(scene->activity(slot).launches == 20);
        if (slot < 200)
            REQUIRE(scene->activity(slot).absorbed > 0);
    }
}

TEST_CASE("the first fighter loss survives pressure and its pending shots drain",
          "[fleet][saturation][fighter-loss]") {
    const auto scene = std::make_unique<Scenario>(Density::dense);
    const auto original = scene->state(ships).id;
    for (unsigned step = 0; step < 2 * region_hz && scene->state(ships).id == original; ++step) {
        REQUIRE(scene->fire(original) == ngen::Result<std::monostate>{ngen::Error::capacity});
        scene->step();
    }
    const auto replacement = scene->state(ships);
    REQUIRE(replacement.id != original);
    REQUIRE(original.slot == 200);
    REQUIRE(original.generation == 1);
    REQUIRE(replacement.tick.value == 80);
    std::cout << "fighter_loss slot=" << original.slot << " generation=" << original.generation
              << " observed=" << replacement.tick.value << '\n';
    CHECK(scene->fire(original) == ngen::Result<std::monostate>{ngen::Error::stale});
    CHECK(scene->fire(replacement.id) == ngen::Result<std::monostate>{ngen::Error::capacity});
    const auto before = scene->totals();
    for (unsigned step = 0; step < region_hz; ++step)
        scene->step(Scenario::Refill::hold);
    CHECK(scene->totals().prior_owner_hits >= before.prior_owner_hits + 10);
    CHECK(scene->totals().live_pulses == 0);
    CHECK(scene->totals().hits == before.hits + 10000);
}

TEST_CASE("replacement changes identity without cancelling the lost ship's pending effects",
          "[fleet]") {
    auto scene = std::make_unique<Scenario>(Density::dense);
    const auto first = scene->state(0).id;
    for (int i = 0; i < 120; ++i)
        scene->step();
    const auto &total = scene->totals();
    REQUIRE(total.replacements > 0);
    CHECK(scene->state(0).id != first);
    CHECK(total.prior_owner_hits > 0);
    CHECK(total.hits + total.misses == 40000);
    CHECK(total.live_pulses == 10000);
    CHECK(total.views == 512);
    CHECK(total.bytes >= 20 * total.views);
    CHECK(total.bytes <= 92 * total.views);
    std::uint64_t losses{};
    for (std::size_t i = 0; i < 1000; ++i) {
        const auto &activity = scene->activity(i);
        losses += activity.losses;
        REQUIRE(scene->state(i).id.generation == 1 + activity.losses);
        REQUIRE(activity.launches == 50);
    }
    CHECK(losses == total.replacements);
}

TEST_CASE("the scenario seed repeats trajectories, activity and loss identities", "[fleet]") {
    const auto run = [](std::uint32_t seed) {
        auto scene = std::make_unique<Scenario>(Density::dense, seed);
        for (int i = 0; i < 60; ++i)
            scene->step();
        return scene;
    };
    const auto first = run(80627);
    const auto repeated = run(80627);
    REQUIRE(first->totals() == repeated->totals());
    for (std::size_t i = 0; i < 1000; ++i) {
        REQUIRE(first->activity(i) == repeated->activity(i));
        REQUIRE(first->state(i).position_metres == repeated->state(i).position_metres);
        REQUIRE(first->state(i).id.generation == repeated->state(i).id.generation);
    }
    CHECK(run(711)->totals() != first->totals());
}

TEST_CASE("every pilot steers and mixed congestion deflects and slows traffic", "[fleet]") {
    double clear_distance{};
    for (auto density : {Density::sparse, Density::dense}) {
        const auto scene = std::make_unique<Scenario>(density);
        for (int i = 0; i < 360; ++i)
            scene->step();
        const auto &total = scene->totals();
        REQUIRE(total.steps == 720);
        CHECK(total.sweeps == 7200000);
        CHECK(total.hits + total.misses == 120000);
        CHECK(total.live_pulses == 10000);
        CHECK(total.views == 1536);
        CHECK(total.bytes == 141312);
        std::cout << "density=" << (density == Density::sparse ? "sparse" : "dense")
                  << " hits=" << total.hits << " misses=" << total.misses
                  << " prior=" << total.prior_owner_hits << " losses=" << total.replacements
                  << " ship_contacts=" << total.ship_contacts
                  << " object_contacts=" << total.object_contacts
                  << " ship_rebounds=" << total.ship_rebounds
                  << " object_rebounds=" << total.object_rebounds << " travel_m=" << std::fixed
                  << std::setprecision(3) << total.distance << " bytes=" << total.bytes << '\n';
        for (std::size_t slot = 0; slot < 1000; ++slot) {
            CAPTURE(slot);
            REQUIRE(scene->activity(slot).decisions == 60);
            REQUIRE(scene->activity(slot).launches == 130);
            REQUIRE(scene->activity(slot).moves > 0);
            REQUIRE(scene->activity(slot).absorbed > 0);
            if (density == Density::dense) {
                // Every shot lands in these lanes. Only those hits may spend hull or shields.
                const auto durability = slot < 120   ? 30U
                                        : slot < 180 ? 44U
                                        : slot < 200 ? 58U
                                                     : 14U;
                REQUIRE(scene->activity(slot).losses == 120 / durability);
            }
        }
        if (density == Density::sparse) {
            CHECK(total.ship_contacts == 0);
            CHECK(total.object_contacts == 0);
            clear_distance = total.distance;
        } else {
            CHECK(total.ship_contacts > 0);
            CHECK(total.object_contacts > 0);
            CHECK(total.ship_rebounds > 0);
            CHECK(total.object_rebounds > 0);
            CHECK(total.distance < clear_distance);
            CHECK(total.hits == 120000);
            // Ten old-source hits follow each loss, truncated at shot 120.
            CHECK(total.prior_owner_hits == 67480);
        }
    }
}
