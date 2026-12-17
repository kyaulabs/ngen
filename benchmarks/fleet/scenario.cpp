#include "scenario.hpp"
#include <algorithm>
#include <cmath>
#include <random>
#include <span>
#include <stdexcept>

namespace ngen::fleet {
using namespace physics;
namespace {
const Fit &fit(std::size_t slot) {
    for (const auto &item : fits) {
        if (slot < item.count)
            return item;
        slot -= item.count;
    }
    throw std::out_of_range("fleet catalog");
}
} // namespace

Scenario::Scenario(Density density, std::uint32_t seed)
    : world_(std::get<std::unique_ptr<World>>(
          World::create({}, {}, World::Contact::buffered, craft + obstacles))) {
    if (density != Density::sparse && density != Density::dense)
        throw std::invalid_argument("unknown fleet density");
    const auto spacing = density == Density::dense ? dense : sparse;
    std::mt19937 stream(seed);
    for (std::size_t i = 0; i < craft; ++i) {
        auto &pilot = pilots_[i];
        const auto &model = fit(i);
        const auto group = i / 4;
        const auto row = group / 25;
        const auto x = (model.length + spacing.gap) * (i % 2 ? .5 : -.5);
        const auto y =
            300.0 * static_cast<double>(row) + (i % 4 < 2 ? -.5 : .5) * opposing_distance;
        const auto z = 80.0 * static_cast<double>(group % 25);
        pilot.start = {{model.length / 2, model.width / 2, model.width / 2}, {x, y, z}, model.mass};
        pilot.phase = i % 4 ? pilots_[i - 1].phase : static_cast<unsigned>(stream() % 10);
        pilot.hull = model.hull;
        pilot.shield = model.shield;
        pilot.body = std::get<BodyId>(world_->add_box(pilot.start));
        if (i < ships)
            ++totals_.primaries;
        else
            ++totals_.fighters;
    }
    for (std::size_t view = 0; view < recipients; ++view)
        (void)std::get<std::monostate>(observe(pilots_[view * ships / recipients].body));
    // Two end stops and eight side panels per pair, all in the same Jolt domain.
    for (std::size_t i = 0; i < craft; i += 2) {
        const auto &model = fit(i);
        const auto [x, y, z] = pilots_[i + 1].start.position_metres;
        const auto end = static_cast<float>(x + model.length / 2 + spacing.outer_clearance);
        const auto add = [&](Box box) {
            box.dynamic = false;
            const auto id = std::get<BodyId>(world_->add_box(box));
            ++totals_.statics;
            return id;
        };
        const auto side = model.width / 2 + 2;
        pilots_[i].stop = add({{1, side, side}, {-end - 1, y, z}});
        pilots_[i + 1].stop = add({{1, side, side}, {end + 1, y, z}});
        for (const auto offset : {-1.5, -.5, .5, 1.5}) {
            const auto panel = end * offset / 2;
            add({{end / 4, side, 1}, {panel, y, z - side - 1}});
            add({{end / 4, side, 1}, {panel, y, z + side + 1}});
        }
    }
    // Start mid-stream: every emitter has ten live pulses, staggered by six
    // flight quanta. A new pulse occupies a slot only after the previous hit or miss.
    for (std::size_t i = 0; i < pulses_.size(); ++i) {
        const auto slot = i / effects_per_craft;
        const auto age = static_cast<unsigned>(i % effects_per_craft) * interval_steps;
        const auto &pilot = pilots_[slot];
        (void)std::get<std::monostate>(launch(pilot.body, age + pilot.phase % interval_steps));
    }
}

namespace {
constexpr double stride(std::size_t slot) {
    return (slot % 4 < 2 ? opposing_distance : -opposing_distance) / lifetime_steps;
}
} // namespace

Result<std::monostate> Scenario::launch(BodyId source, unsigned elapsed) {
    const auto current = world_->state(source);
    if (const auto *error = std::get_if<Error>(&current))
        return *error;
    const auto slot = source.slot;
    if (slot >= pilots_.size() || pilots_[slot].body != source)
        return Error::stale;
    auto &pilot = pilots_[slot];
    const auto bank = std::span{pulses_}.subspan(slot * effects_per_craft, effects_per_craft);
    const auto free = std::ranges::find(bank, BodyId{}, &Pulse::source);
    if (free == bank.end())
        return Error::capacity;
    *free = {source, std::get<BodyState>(current).position_metres};
    free->point[1] = pilot.start.position_metres[1] + stride(slot) * elapsed;
    ++pilot.activity.launches;
    ++totals_.live_pulses;
    return std::monostate{};
}

void Scenario::resolve(Refill refill) {
    // The fixture's damage proxies are moving X/Z rectangles on the opposing
    // lane's fixed Y plane. A segment crosses it once, at its terminal endpoint.
    static_assert(opposing_distance <= pulse_range);
    for (std::size_t i = 0; i < pulses_.size(); ++i) {
        auto &pulse = pulses_[i];
        if (!pulse.source.world)
            continue;
        const auto slot = i / effects_per_craft;
        const auto target = slot ^ 2U;
        auto &other = pilots_[target];
        const auto plane = other.start.position_metres[1];
        const auto dy = stride(slot);
        pulse.point[1] += dy;
        ++totals_.sweeps;
        if ((plane - pulse.point[1]) * dy > 0)
            continue;
        --totals_.live_pulses;
        const auto center = state(target).position_metres;
        const auto half = other.start.half_extent_metres;
        if (std::abs(pulse.point[0] - center[0]) <= half[0] &&
            std::abs(pulse.point[2] - center[2]) <= half[2]) {
            ++totals_.hits;
            totals_.prior_owner_hits += pulse.source != pilots_[slot].body;
            if (other.shield) {
                --other.shield;
                ++other.activity.absorbed;
            } else if (other.hull) {
                --other.hull;
            }
        } else {
            ++totals_.misses;
        }
        pulse.source = {};
        if (refill == Refill::automatic)
            (void)std::get<std::monostate>(fire(pilots_[slot].body));
    }
}

void Scenario::replace_losses() {
    // All effects at this instant use the pre-loss identities. Vacate the
    // whole batch first so a departing neighbour cannot obstruct an entry.
    for (auto &pilot : pilots_)
        if (!pilot.hull)
            (void)std::get<std::monostate>(world_->retire(pilot.body));
    for (std::size_t i = 0; i < craft; ++i) {
        auto &pilot = pilots_[i];
        if (pilot.hull)
            continue;
        const auto &model = fit(i);
        const auto entry = world_->add_clear_box(pilot.start);
        if (!std::holds_alternative<BodyId>(entry))
            throw std::runtime_error("fleet entry unavailable");
        pilot.body = std::get<BodyId>(entry);
        pilot.intent = 0;
        pilot.hull = model.hull;
        pilot.shield = model.shield;
        ++pilot.activity.losses;
        ++totals_.replacements;
    }
}

Result<std::monostate> Scenario::observe(BodyId primary) {
    const auto current = world_->state(primary);
    if (const auto *error = std::get_if<Error>(&current))
        return *error;
    if (primary.slot >= craft || pilots_[primary.slot].body != primary)
        return Error::stale;
    if (primary.slot >= ships)
        return Error::invalid;
    const auto free = std::ranges::find(observers_, craft, &Observer::slot);
    if (free == observers_.end())
        return Error::capacity;
    free->slot = primary.slot;
    return std::monostate{};
}

void Scenario::publish() {
    namespace rep = net::replication;
    const auto identity = [&](std::size_t i) {
        const auto body = pilots_[i].body;
        return body.generation * craft + body.slot + 1;
    };
    for (auto &observer : observers_) {
        const auto slot = observer.slot;
        const auto own = identity(slot);
        if (observer.controlled != own) {
            observer.controlled = own;
            observer.channel.emplace(rep::Interest{own, 90000, view_bytes});
        }
        // Fixed 64-slot interest cells include both friendly neighbours and
        // opposing craft. Publish a full view; there is no network feedback.
        std::array<rep::Candidate, rep::candidate_capacity> candidates{};
        const auto first = slot - slot % candidates.size();
        for (std::size_t j = 0; j < candidates.size(); ++j) {
            const auto i = first + j;
            const auto position = state(i).position_metres;
            auto &candidate = candidates[j];
            candidate.id = identity(i);
            candidate.immediate_threat = i == (slot ^ 2U);
            for (std::size_t axis = 0; axis < position.size(); ++axis)
                candidate.position_mm[axis] =
                    static_cast<std::int32_t>(std::lround(position[axis] * 1000));
        }
        auto &channel = observer.channel;
        if (!channel)
            throw std::logic_error("missing fleet view");
        const auto frame = std::get<rep::Frame>(channel->publish({totals_.steps}, candidates));
        totals_.bytes += frame.bytes().size();
        ++totals_.views;
    }
}

void Scenario::step(Refill refill) {
    for (unsigned substep = 0; substep < flight_hz / region_hz; ++substep) {
        constexpr float max_acceleration = 16.F;
        std::array<double, craft> prior{};
        std::array<float, craft> speed{};
        for (std::size_t i = 0; i < craft; ++i) {
            auto &pilot = pilots_[i];
            const auto before = state(i);
            prior[i] = before.position_metres[0];
            speed[i] = before.velocity_mps[0];
            constexpr auto period = flight_hz / ai_hz;
            if (totals_.steps % period == 0) {
                const auto phase = totals_.steps / period + pilot.phase;
                const bool outward = phase % (std::uint64_t{2} * ai_hz) < ai_hz;
                const auto offset = outward == (i % 2 != 0) ? 3.0 : -3.0;
                const auto goal = pilot.start.position_metres[0] + offset;
                pilot.intent = static_cast<float>(std::clamp(3 * (goal - prior[i]), -4.0, 4.0));
                ++pilot.activity.decisions;
            }
            const auto acceleration =
                std::clamp(10 * (pilot.intent - speed[i]), -max_acceleration, max_acceleration);
            const auto thrust = static_cast<float>(pilot.start.mass_kg) * acceleration;
            (void)std::get<std::monostate>(world_->apply(pilot.body, {thrust, 0, 0}));
        }
        (void)std::get<Tick>(world_->step());
        ++totals_.steps;
        resolve(refill);
        for (std::size_t i = 0; i < craft; ++i) {
            auto &pilot = pilots_[i];
            const auto after = state(i);
            const auto moved = std::abs(after.position_metres[0] - prior[i]);
            totals_.distance += moved;
            pilot.activity.moves += moved > 0;
            // Count only reversals too large for a single steering command.
            // Sample each friendly pair once, from its left-hand member.
            const auto rebound = speed[i] * after.velocity_mps[0] < 0 &&
                                 std::abs(speed[i]) > max_acceleration / flight_hz;
            if (std::get<bool>(world_->in_contact(pilot.body, pilot.stop))) {
                ++totals_.object_contacts;
                totals_.object_rebounds += rebound;
            }
            if (i % 2 == 0 && std::get<bool>(world_->in_contact(pilot.body, pilots_[i + 1].body))) {
                ++totals_.ship_contacts;
                totals_.ship_rebounds += rebound;
            }
        }
        replace_losses();
        if (totals_.steps % (flight_hz / interest_hz) == 0)
            publish();
    }
}
BodyState Scenario::state(std::size_t slot) const {
    return std::get<BodyState>(world_->state(pilots_.at(slot).body));
}
} // namespace ngen::fleet
