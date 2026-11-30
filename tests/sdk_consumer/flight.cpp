#include "navigation/session.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace nav = ngen::navigation;
using ngen::Error;
using ngen::Tick;

namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class T> T succeeded(ngen::Result<T> result, const char *action) {
    if (const auto *error = std::get_if<Error>(&result))
        throw std::runtime_error(std::string(action) +
                                 " rejected: " + std::to_string(static_cast<unsigned>(*error)));
    return std::get<T>(std::move(result));
}

template <class T>
void rejected(const ngen::Result<T> &result, Error expected, const char *message) {
    const auto *actual = std::get_if<Error>(&result);
    require(actual && *actual == expected, message);
}

void crossing() {
    const nav::Route route{
        {{{145'000'000'000, .25}, {}, {}}}, {{{145'000'000'036, 1.75}, {}, {}}}, 3, 17};
    auto session = succeeded(nav::Session::create(route, {}), "create vessel");
    const auto entry = succeeded(session->begin_from_berth({Tick{0}, 1}, route), "enter route");
    require(entry.phase == nav::Phase::entry && entry.local.has_value(), "entry lost the body");
    const auto committed = succeeded(session->step(), "commit route");
    require(committed.phase == nav::Phase::transit && committed.tick == Tick{1} && !committed.local,
            "committed transit retained the source contact body");
    for (unsigned i = 0; i < route.duration_ticks; ++i)
        succeeded(session->step(), "cross route");
    const auto exit = session->snapshot();
    require(exit.phase == nav::Phase::exit && exit.tick == Tick{4} && !exit.local,
            "exit must wait at a tick barrier without a body");
    const nav::Command arrival{exit.tick, 2};
    rejected(session->arrive(arrival, entry.trip), Error::busy,
             "an unprepared destination must not arrive");
    const nav::CollisionSite stale{route.destination, route.collision_revision + 1, {}};
    rejected(session->arrive(arrival, entry.trip, &stale), Error::stale,
             "a stale collision profile must not arrive");
    const std::array<nav::StaticBox, nav::Session::obstacle_capacity + 1> over_capacity{};
    const nav::CollisionSite oversized{route.destination, route.collision_revision, over_capacity};
    rejected(session->arrive(arrival, entry.trip, &oversized), Error::capacity,
             "an oversized collision site must not arrive");
    const std::array blocked{nav::StaticBox{}};
    const nav::CollisionSite occupied{route.destination, route.collision_revision, blocked};
    rejected(session->arrive(arrival, entry.trip, &occupied), Error::busy,
             "an occupied berth must not arrive");
    const auto waiting = session->snapshot();
    require(waiting.phase == exit.phase && waiting.tick == exit.tick && !waiting.local,
            "refused arrivals mutated the crossing");

    nav::Snapshot arrived;
    {
        const std::array obstacles{nav::StaticBox{{1, 1, 1}, {5, 0, 0}}};
        const nav::CollisionSite ready{route.destination, route.collision_revision, obstacles};
        arrived = succeeded(session->arrive(arrival, entry.trip, &ready), "prepared arrival");
        rejected(session->arrive(arrival, entry.trip, &ready), Error::order,
                 "a duplicate arrival must not re-create contact");
    } // Subsequent steps must not borrow from the supplied collision profile.
    require(arrived.phase == nav::Phase::arrived && arrived.tick == exit.tick && arrived.local &&
                arrived.local->frame.origin == route.destination && entry.local &&
                arrived.local->frame.stamp.id != entry.local->frame.stamp.id,
            "prepared arrival did not publish a fresh destination contact body at the same tick");
    succeeded(session->submit({Tick{5}, 3}, nav::Destination{{20, 0, 0}}), "steer toward wall");
    for (unsigned i = 0; i < 240; ++i)
        succeeded(session->step(), "run destination contacts");
    auto contact = session->snapshot();
    require(contact.local && contact.local->position_metres[0] > 1.9 &&
                contact.local->position_metres[0] < 2.1,
            "installed flight crossed or failed to reach the destination wall");

    const nav::Route back{route.destination, route.source, 2, 18};
    const nav::Command departure{contact.tick, 4};
    rejected(session->begin_from_berth(departure, back), Error::invalid,
             "a vessel outside the berth must not depart");
    succeeded(session->submit({Tick{contact.tick.value + 1}, 4}, nav::Destination{{}}),
              "approach the return berth");
    for (unsigned i = 0; i < 240; ++i)
        contact = succeeded(session->step(), "approach return berth");
    const auto returning =
        succeeded(session->begin_from_berth({contact.tick, 5}, back), "capture return berth");
    for (unsigned i = 0; i <= back.duration_ticks; ++i)
        succeeded(session->step(), "cross return route");
    const nav::CollisionSite empty{back.destination, back.collision_revision, {}};
    const auto returned =
        succeeded(session->arrive({session->snapshot().tick, 6}, returning.trip, &empty),
                  "arrive at intentionally empty site");
    require(returned.local && returned.local->frame.origin == route.source,
            "return did not restore source contacts");
}

void pilot_and_cancel() {
    const nav::Route route{{}, {{{1, 0}, {}, {}}}, 2, 1};
    auto session = succeeded(nav::Session::create(route, {}, {}, Tick{8}), "create local vessel");
    const auto initial = session->snapshot();
    succeeded(session->submit({Tick{9}, 1}, nav::SetMode{nav::Mode::direct}), "enter direct mode");
    succeeded(session->submit({Tick{9}, 2}, nav::Pilot{{1, 0, 0}, {}, false}), "apply thrust");
    rejected(session->begin_from_berth({Tick{8}, 3}, route), Error::busy,
             "pending pilot command must keep the berth closed");
    const auto moving = succeeded(session->step(), "advance direct pilot");
    require(moving.tick == Tick{9} && moving.local && moving.local->mode == nav::Mode::direct &&
                moving.local->position_metres[0] > 0 && moving.local->velocity_mps[0] > 0,
            "direct input did not move the native body on the next fixed tick");
    rejected(session->begin_from_berth({Tick{9}, 3}, route), Error::invalid,
             "direct flight must not capture the berth");
    succeeded(session->submit({Tick{10}, 3}, nav::Destination{{}}), "approach the local berth");
    for (unsigned i = 0; i < 120; ++i)
        succeeded(session->step(), "settle contact vessel at berth");
    const auto settled = session->snapshot();
    const auto entry = succeeded(session->begin_from_berth({settled.tick, 4}, route), "arm route");
    const auto cancelled = succeeded(session->cancel({entry.tick, 5}, entry.trip), "cancel entry");
    require(cancelled.phase == nav::Phase::local && cancelled.tick == settled.tick &&
                cancelled.local && initial.local &&
                cancelled.local->frame.stamp.id == initial.local->frame.stamp.id,
            "cancelled entry replaced the original contact body or advanced the tick");
}
} // namespace

int main() try {
    pilot_and_cancel();
    crossing();
    std::cout << "Installed Flight SDK: fixed-tick pilot and prepared native crossings passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
