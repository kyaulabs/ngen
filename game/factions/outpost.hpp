#pragma once

#include "script/lua_rule.hpp"
#include <cstdint>
#include <variant>

namespace ngen::factions {
enum class Phase : std::uint8_t { waiting, supply, held, lost };
enum class Signal : std::uint8_t { none, ore_available, part_available, outpost_lost };
enum class Order : std::uint8_t { hold, produce, establish, withdraw };

struct Observation {
    Phase phase{};
    Signal signal{};
};
using Proposal = std::variant<Order, script::Failure>;

// Evaluates one first-party decision. The durable owner validates and applies
// the proposal against its observed outpost version; a hold requires no write.
[[nodiscard]] Proposal decide(Observation observation);
} // namespace ngen::factions
