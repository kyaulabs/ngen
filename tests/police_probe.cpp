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
        if (action == "strike" || action == "duel") {
            const auto expected = action == "strike" ? Verdict::crime : Verdict::lawless;
            if (game.strike(actor, at) != Result<Verdict>{expected})
                return 1;
        } else if (action == "defend") {
            if (game.strike(victim, at) != Result<Verdict>{Verdict::defense})
                return 1;
        } else if (action == "chain" || action == "drone") {
            const bool legal = action == "chain";
            const auto grant = legal ? std::get<Boundary>(game.permit(true)) : at;
            if (game.act(actor, grant, {Source::drone, Ship::rival, Spread::chain}) !=
                Result<Verdict>{legal ? Verdict::permitted : Verdict::crime})
                return 1;
        } else if (action == "handoff") {
            if (!std::holds_alternative<Boundary>(game.assign_drone(Ship::bystander)))
                return 1;
        } else if (action == "out" || action == "home") {
            const auto system = action == "out" ? 2U : 1U;
            if (!std::holds_alternative<Boundary>(game.cross(actor, at, system)) ||
                !std::holds_alternative<Boundary>(game.cross(victim, game.boundary(), system)))
                return 1;
        } else if (action == "blocked") {
            if (game.cross(actor, at, 1) != Result<Boundary>{Error::busy})
                return 1;
        } else if (action == "flee") {
            if (!std::holds_alternative<Boundary>(game.cross(victim, at, 2)))
                return 1;
        } else if (action == "logout") {
            if (!game.disconnect(actor))
                return 1;
        } else if (action == "retired") {
            for (const auto binding : {actor, Control{UINT64_MAX}})
                if (game.act(binding, at, {Source::direct, Ship::bystander}) !=
                    Result<Verdict>{Error::stale})
                    return 1;
        } else if (action != "clock" && action != "trace") {
            return 2;
        }
        // No scripted action in this probe authorizes pursuing either victim.
        if (game.response(Ship::rival) || game.response(Ship::bystander))
            return 1;
        const auto unit = game.response(Ship::player).value_or(Response{});
        const auto hulls = game.health();
        if (action == "trace") {
            std::cout << hulls.bystander.hull << ' ' << game.traces().size();
            for (const auto &trace : game.traces())
                std::cout << ' ' << trace.primary.value << ' ' << trace.secondary.value;
            for (const auto &crime : game.crimes())
                std::cout << ' ' << crime.when.tick.value << ' ' << crime.system << ' '
                          << static_cast<unsigned>(crime.actor) << ' '
                          << static_cast<unsigned>(crime.victim) << ' ' << crime.cause;
            std::cout << '\n' << std::flush;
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
