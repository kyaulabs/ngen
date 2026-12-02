#include "net/replication/interest.hpp"
#include <algorithm>
#include <tuple>

namespace ngen::net::replication {
namespace {
std::uint64_t distance_squared(const Candidate &left, const Candidate &right) {
    // At most 3 * (2e9)^2 after coordinate validation below.
    std::uint64_t result{};
    for (std::size_t axis = 0; axis < left.position_mm.size(); ++axis) {
        const auto delta =
            static_cast<std::int64_t>(left.position_mm[axis]) - right.position_mm[axis];
        result += static_cast<std::uint64_t>(delta * delta);
    }
    return result;
}
struct Ranked {
    EntityState state;
    std::uint64_t distance{};
};
} // namespace
Result<View> select(Interest interest, std::span<const Candidate> world) {
    if (!interest.controlled || interest.radius_mm < 0 ||
        interest.radius_mm > coordinate_limit_mm ||
        interest.payload_bytes < header_bytes + record_bytes ||
        interest.payload_bytes > max_payload)
        return Error::invalid;
    if (world.size() > candidate_capacity)
        return Error::capacity;
    std::array<Candidate, candidate_capacity> sorted{};
    std::ranges::copy(world, sorted.begin());
    const auto source = std::span{sorted}.first(world.size());
    std::ranges::sort(source, {}, &Candidate::id);
    const auto own = std::ranges::find(source, interest.controlled, &Candidate::id);
    if (own == source.end())
        return Error::stale;
    for (const auto &item : source) {
        if (!item.id || !std::ranges::all_of(item.position_mm, [](auto i) {
                return i >= -coordinate_limit_mm && i <= coordinate_limit_mm;
            }))
            return Error::invalid;
    }
    if (std::ranges::adjacent_find(source, {}, &Candidate::id) != source.end())
        return Error::invalid;

    const auto max_records = (interest.payload_bytes - header_bytes) / record_bytes;
    const auto radius = static_cast<std::uint64_t>(interest.radius_mm);
    std::array<Ranked, candidate_capacity> eligible{};
    std::size_t count{}, protected_count{};
    for (const auto &item : source) {
        const auto priority = item.id == interest.controlled ? Priority::controlled
                              : item.immediate_threat        ? Priority::threat
                                                             : Priority::nearby;
        const auto distance = distance_squared(item, *own);
        if (priority != Priority::nearby)
            ++protected_count;
        else if (distance > radius * radius)
            continue;
        eligible[count++] = {{item.id, item.position_mm, priority}, distance};
    }
    if (protected_count > max_records)
        return Error::capacity;
    const auto entries = std::span{eligible}.first(count);
    std::ranges::sort(entries, [](const Ranked &left, const Ranked &right) {
        return std::tie(left.state.priority, left.distance, left.state.id) <
               std::tie(right.state.priority, right.distance, right.state.id);
    });
    View view;
    view.count = std::min(count, max_records);
    const auto selected = std::span{view.items}.first(view.count);
    std::ranges::transform(entries.first(view.count), selected.begin(), &Ranked::state);
    std::ranges::sort(selected, {}, &EntityState::id);
    return view;
}
} // namespace ngen::net::replication
