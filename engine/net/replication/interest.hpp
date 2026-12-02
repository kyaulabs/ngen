#pragma once
#include "core/values.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ngen::net::replication {
inline constexpr std::size_t candidate_capacity = 64;
inline constexpr std::size_t view_capacity = 4;
inline constexpr std::size_t header_bytes = 20;
inline constexpr std::size_t record_bytes = 24;
inline constexpr std::size_t max_payload = header_bytes + record_bytes * view_capacity;
inline constexpr std::int32_t coordinate_limit_mm = 1000000000;

// Trusted authoritative candidates for this recipient, in one fixed frame.
// Relevance is not an authorization or fog-of-war decision.
struct Candidate {
    std::uint64_t id{};
    std::array<std::int32_t, 3> position_mm{};
    bool immediate_threat{};
};
struct Interest {
    std::uint64_t controlled{};
    std::int32_t radius_mm{};
    std::size_t payload_bytes{max_payload};
};
enum class Priority : std::uint8_t { absent, controlled, threat, nearby };
struct EntityState {
    std::uint64_t id{};
    std::array<std::int32_t, 3> position_mm{};
    Priority priority{};
    bool operator==(const EntityState &) const = default;
};
struct View {
    std::array<EntityState, view_capacity> items{};
    std::size_t count{};
};

// Returns a canonical ID-sorted view. Controlled and threat records must all
// fit; only nearby records are trimmed, nearest first with an ID tie break.
[[nodiscard]] Result<View> select(Interest interest, std::span<const Candidate> world);
} // namespace ngen::net::replication
