#include "factions/outpost.hpp"
#include "quests/survey.hpp"

#include <array>
#include <charconv>
#include <cstdio>
#include <exception>
#include <optional>
#include <string_view>

namespace {
std::optional<std::uint8_t> number(std::string_view field) {
    std::uint8_t value{};
    const auto *begin = field.data();
    const auto *end = begin + field.size();
    const auto parsed = std::from_chars(begin, end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        return {};
    return value;
}

int plan(ngen::factions::Observation observation) {
    using namespace ngen::factions;
    const auto proposal = decide(observation);
    const auto *order = std::get_if<Order>(&proposal);
    if (!order)
        return 1;
    switch (*order) {
    case Order::hold:
        std::puts("hold");
        break;
    case Order::produce:
        std::puts("produce");
        break;
    case Order::establish:
        std::puts("establish");
        break;
    case Order::withdraw:
        std::puts("withdraw");
        break;
    }
    return 0;
}

int encounter(std::string_view outcome) {
    using namespace ngen::quests;
    if (outcome != "win" && outcome != "loss")
        return 2;
    Survey career;
    const std::array route{Action::learn_law, Action::join_survey, Action::accept_risk,
                           Action::mine,
                           outcome == "win" ? Action::defeat_rival : Action::lose_ship};
    for (const auto action : route) {
        if (!std::holds_alternative<Receipt>(career.step({career.revision(), action})))
            return 1;
    }
    if (career.snapshot().stage == Stage::returning) {
        std::puts("cleared");
        return 0;
    }
    if (career.snapshot().stage == Stage::lost) {
        std::puts("lost");
        return 0;
    }
    return 1;
}
} // namespace

int main(int argc, char **argv) try {
    if (argc == 4 && std::string_view(argv[1]) == "plan") {
        const auto phase = number(argv[2]);
        const auto signal = number(argv[3]);
        if (!phase || !signal)
            return 2;
        return plan({static_cast<ngen::factions::Phase>(*phase),
                     static_cast<ngen::factions::Signal>(*signal)});
    }
    if (argc == 3 && std::string_view(argv[1]) == "encounter")
        return encounter(argv[2]);
    return 2;
} catch (const std::exception &) {
    return 1;
}
