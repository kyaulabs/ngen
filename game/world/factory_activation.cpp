#include "world/factory_activation.hpp"
#include <algorithm>
#include <utility>

namespace ngen::world {
FactoryActivation::FactoryActivation(FactorySite site) : site_{site} {}

Result<FactoryView> FactoryActivation::enter(std::uint64_t admission) {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    const auto &identity = site_.identity;
    if (admission == 0 || identity.factory == 0 || identity.tender == 0 || identity.mission == 0 ||
        identity.job == 0)
        return Error::invalid;
    if (std::ranges::find(observers_, admission) != observers_.end())
        return view();
    const auto slot = std::ranges::find(observers_, 0);
    if (slot == observers_.end())
        return Error::capacity;

    if (!world_) {
        auto prepared = physics::World::create(site_.origin);
        if (const auto *error = std::get_if<Error>(&prepared))
            return *error;
        auto &candidate = std::get<std::unique_ptr<physics::World>>(prepared);
        const auto station = candidate->add_box(
            {.half_extent_metres = {8, 8, 8}, .position_metres = {0, 0, -12}, .dynamic = false});
        if (const auto *error = std::get_if<Error>(&station))
            return *error;
        const auto tender = candidate->add_box({.half_extent_metres = {2, 1, 1},
                                                .position_metres = site_.tender_metres,
                                                .dynamic = false});
        if (const auto *error = std::get_if<Error>(&tender))
            return *error;
        const auto station_pose = candidate->state(std::get<physics::BodyId>(station));
        const auto tender_pose = candidate->state(std::get<physics::BodyId>(tender));
        if (const auto *error = std::get_if<Error>(&station_pose))
            return *error;
        if (const auto *error = std::get_if<Error>(&tender_pose))
            return *error;
        const auto &local_station = std::get<physics::BodyState>(station_pose);
        const auto &local_tender = std::get<physics::BodyState>(tender_pose);
        detail_ = FactoryDetail{local_station.id.world, local_station.position_metres,
                                local_tender.position_metres};
        world_ = std::move(candidate);
    }
    *slot = admission;
    return view();
}

Result<FactoryView> FactoryActivation::leave(Departure departure) {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    if (departure.admission == 0)
        return Error::invalid;
    if (!detail_ || detail_->instance != departure.instance)
        return Error::stale;
    const auto slot = std::ranges::find(observers_, departure.admission);
    if (slot == observers_.end())
        return Error::stale;
    *slot = 0;
    if (std::ranges::all_of(observers_, [](const auto observer) { return observer == 0; })) {
        world_.reset();
        detail_.reset();
    }
    return view();
}

Result<FactoryView> FactoryActivation::view() const {
    if (owner_ != std::this_thread::get_id())
        return Error::order;
    const auto empty = static_cast<unsigned>(std::ranges::count(observers_, 0));
    return FactoryView{site_.identity, capacity - empty, detail_};
}
} // namespace ngen::world
