#include "fleet/scenario.hpp"
#include <catch2/catch_test_macros.hpp>
#include <iomanip>
#include <iostream>
#include <memory>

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
