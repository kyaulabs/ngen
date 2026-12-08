#include "world/factory_activation.hpp"
#include "travel/system_manifest.hpp"
#include <catch2/catch_test_macros.hpp>
#include <variant>

namespace {
using namespace ngen;
using namespace ngen::world;

FactorySite station() {
    const auto systems = travel::streaming_fixture(404);
    const auto &site = systems.systems[1];
    return {{site.id, 42, 19, 500}, site.berth, {32, -4, 0}};
}

FactoryView ready(Result<FactoryView> result) {
    REQUIRE(std::holds_alternative<FactoryView>(result));
    return std::get<FactoryView>(result);
}

FactoryDetail materialized(const FactoryView &view) {
    if (view.detail)
        return *view.detail;
    FAIL("expected a published native detail");
    return {};
}
} // namespace

TEST_CASE("Overlapping visits share one native factory detail and release it once") {
    const auto definition = station();
    FactoryActivation factory{definition};
    const auto coarse = ready(factory.view());
    REQUIRE(coarse.identity == definition.identity);
    REQUIRE_FALSE(coarse.detail);

    const auto first = ready(factory.enter(10));
    const auto scene = materialized(first);
    CHECK(scene.factory_metres == std::array<double, 3>{0, 0, -12});
    CHECK(scene.tender_metres == definition.tender_metres);
    CHECK(scene.instance != 0);
    CHECK(first.identity == coarse.identity);
    CHECK(ready(factory.enter(10)) == first);
    const auto second = ready(factory.enter(11));
    CHECK(second.observers == 2);
    CHECK(second.detail == first.detail);
    CHECK(factory.enter(12) == Result<FactoryView>{Error::capacity});

    const auto detail = ready(factory.leave({10, scene.instance}));
    CHECK(detail.observers == 1);
    CHECK(detail.detail == first.detail);
    CHECK(ready(factory.leave({11, scene.instance})) == coarse);
    const auto reopened = ready(factory.enter(13));
    const auto new_scene = materialized(reopened);
    CHECK(new_scene.instance != scene.instance);
    CHECK(reopened.identity == first.identity);
    CHECK(factory.leave({13, scene.instance}) == Result<FactoryView>{Error::stale});
    CHECK(ready(factory.view()) == reopened);
    CHECK(ready(factory.leave({13, new_scene.instance})) == coarse);
}

TEST_CASE("An unpreparable tender leaves strategic state unchanged") {
    auto definition = station();
    definition.tender_metres[0] = 9000;
    FactoryActivation factory{definition};
    const auto coarse = ready(factory.view());
    CHECK(factory.enter(10) == Result<FactoryView>{Error::invalid});
    CHECK(ready(factory.view()) == coarse);
}
