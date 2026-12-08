#include "travel/system_manifest.hpp"
#include "world/factory_activation.hpp"
#include <exception>
#include <iostream>
#include <variant>

namespace {
using namespace ngen;
using namespace ngen::world;

void report(const Result<FactoryView> &result) {
    if (const auto *error = std::get_if<Error>(&result)) {
        std::cout << "error " << static_cast<unsigned>(*error) << '\n' << std::flush;
        return;
    }
    const auto &view = std::get<FactoryView>(result);
    const auto &key = view.identity;
    std::cout << "ok " << key.factory << ' ' << key.tender << ' ' << key.mission << ' ' << key.job
              << ' ' << view.observers;
    if (const auto &detail = view.detail) {
        std::cout << ' ' << detail->instance;
        for (const auto coordinate : detail->factory_metres)
            std::cout << ' ' << coordinate;
        for (const auto coordinate : detail->tender_metres)
            std::cout << ' ' << coordinate;
    }
    std::cout << '\n' << std::flush;
}
} // namespace

int main() try {
    std::uint64_t job{};
    if (!(std::cin >> job) || job == 0)
        return 2;
    const auto systems = travel::streaming_fixture(404);
    const auto &site = systems.systems[1];
    FactoryActivation factory{{{site.id, 42, 19, job}, site.berth, {32, -4, 0}}};
    report(factory.view());

    for (char action{}; std::cin >> action;) {
        switch (action) {
        case 'e': {
            std::uint64_t admission{};
            if (!(std::cin >> admission))
                return 2;
            report(factory.enter(admission));
            break;
        }
        case 'l': {
            Departure departure;
            if (!(std::cin >> departure.admission >> departure.instance))
                return 2;
            report(factory.leave(departure));
            break;
        }
        case 'q':
            return 0;
        default:
            return 2;
        }
    }
    return 0;
} catch (const std::exception &) {
    std::cerr << "factory activation probe failed\n";
    return 1;
}
