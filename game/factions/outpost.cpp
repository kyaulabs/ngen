#include "factions/outpost.hpp"

namespace ngen::factions {
namespace {
// Only a trusted host can report loss. The rule proposes a single command
// from the phase and one signal; the VM never sees command or storage handles.
constexpr auto rule = R"lua(
    local phase, signal = ...
    if phase == 0 and signal == 1 then return 1 end
    if phase == 1 and signal == 2 then return 2 end
    if phase == 2 and signal == 3 then return 3 end
    return 0
)lua";
static_assert(static_cast<unsigned>(Phase::waiting) == 0 &&
              static_cast<unsigned>(Phase::supply) == 1 && static_cast<unsigned>(Phase::held) == 2);
static_assert(static_cast<unsigned>(Signal::ore_available) == 1 &&
              static_cast<unsigned>(Signal::part_available) == 2 &&
              static_cast<unsigned>(Signal::outpost_lost) == 3);
static_assert(static_cast<unsigned>(Order::hold) == 0 &&
              static_cast<unsigned>(Order::produce) == 1 &&
              static_cast<unsigned>(Order::establish) == 2 &&
              static_cast<unsigned>(Order::withdraw) == 3);
} // namespace

Proposal decide(Observation observation) {
    if (observation.phase > Phase::lost || observation.signal > Signal::outpost_lost)
        return script::Failure::input;
    const auto decision = script::evaluate(rule, {static_cast<std::uint8_t>(observation.phase),
                                                  static_cast<std::uint8_t>(observation.signal)});
    if (const auto *failed = std::get_if<script::Failure>(&decision))
        return *failed;
    const auto action = std::get<std::uint8_t>(decision);
    if (action > static_cast<std::uint8_t>(Order::withdraw))
        return script::Failure::result;
    return static_cast<Order>(action);
}
} // namespace ngen::factions
