#include "security/encounter.hpp"
#include <chrono>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace ngen;
using namespace ngen::security;
using combat::Ship;

// Opt-in local timing, not a CI performance gate. Discard the first 1,000 rows.
int measure() {
    using Clock = std::chrono::steady_clock;
    using std::chrono::duration_cast;
    using std::chrono::nanoseconds;
    for (unsigned trial = 0; trial < 11'000; ++trial) {
        Encounter game;
        const auto a = std::get<Control>(game.connect(Ship::player));
        const auto b = std::get<Control>(game.connect(Ship::rival));
        const auto start = Clock::now();
        const auto first = game.strike(a, game.boundary());
        const auto dispatched = Clock::now();
        if (first != Result<Verdict>{Verdict::crime})
            return 1;
        for (std::uint64_t tick = 2; tick <= 9; ++tick) {
            if (!std::holds_alternative<Boundary>(game.advance({tick})) ||
                !std::holds_alternative<Boundary>(game.end()))
                return 1;
            if (tick < 9 &&
                game.strike(tick % 2 ? a : b, game.boundary()) != Result<Verdict>{Verdict::crime})
                return 1;
        }
        const auto full = Clock::now();
        const auto refused = game.strike(a, game.boundary());
        const auto checked = Clock::now();
        const auto advanced = game.advance({602});
        const auto drained = Clock::now();
        if (refused != Result<Verdict>{Error::capacity} ||
            !std::holds_alternative<Boundary>(advanced) || game.health().player.hull ||
            game.health().rival.hull)
            return 1;
        std::cout << duration_cast<nanoseconds>(dispatched - start).count() << ' '
                  << duration_cast<nanoseconds>(checked - full).count() << ' '
                  << duration_cast<nanoseconds>(drained - checked).count() << '\n';
    }
    return 0;
}
} // namespace

int main(int argc, char **argv) try {
    if (argc == 2 && std::string_view{argv[1]} == "--timing")
        return measure();
    if (argc != 1)
        return 2;
    Encounter game;
    const auto actor = std::get<Control>(game.connect(Ship::player));
    const auto victim = std::get<Control>(game.connect(Ship::rival));
    Tick tick;
    std::string action;
    while (std::cin >> tick.value >> std::setw(8) >> action) {
        if (tick != game.boundary().tick && !std::holds_alternative<Boundary>(game.advance(tick)))
            return 1;
        const auto at = game.boundary();
        if (action == "strike") {
            if (game.strike(actor, at) != Result<Verdict>{Verdict::crime})
                return 1;
        } else if (action == "chain") {
            const auto grant = std::get<Boundary>(game.permit(true));
            if (game.act(actor, grant, {Source::drone, Ship::rival, Spread::chain}) !=
                Result<Verdict>{Verdict::permitted})
                return 1;
        } else if (action == "handoff") {
            if (!std::holds_alternative<Boundary>(game.assign_drone(Ship::bystander)))
                return 1;
        } else if (action == "flee") {
            if (!std::holds_alternative<Boundary>(game.cross(victim, at, 2)))
                return 1;
        } else if (action == "logout") {
            if (!game.disconnect(actor))
                return 1;
        } else if (action != "clock" && action != "trace") {
            return 2;
        }
        const auto unit = game.response(Ship::player).value_or(Response{});
        const auto hulls = game.health();
        if (action == "trace") {
            if (game.traces().empty() || game.crimes().empty())
                return 1;
            const auto &trace = game.traces().front();
            const auto &crime = game.crimes().front();
            std::cout << game.crimes().size() << ' ' << game.traces().size() << ' '
                      << trace.primary.value << ' ' << trace.secondary.value << ' '
                      << hulls.bystander.hull << ' ' << crime.cause << ' '
                      << static_cast<unsigned>(crime.actor) << ' '
                      << static_cast<unsigned>(crime.victim) << '\n'
                      << std::flush;
            continue;
        }
        std::cout << game.crimes().size() << ' ' << unit.dispatched.value << ' '
                  << unit.arrived.value << ' ' << unit.resolved.value << ' ' << hulls.player.hull
                  << ' ' << hulls.rival.hull << ' ' << game.transfer_hold(Ship::player).has_value()
                  << ' ' << game.boundary().encounter << '\n'
                  << std::flush;
    }
    return 0;
} catch (const std::exception &) {
    std::cerr << "police response probe failed\n";
    return 1;
}
