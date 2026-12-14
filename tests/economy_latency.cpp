#include "persistence/economy_worker.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace ngen::persistence;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr Id first = 100000;
struct Request {
    Id actor;
    EconomyCommand command;
};

// Read down each lane independently: no cross-connection reply is needed to
// schedule the next pair. Both lanes contend for the same station head.
std::array<Request, 20> cycle(Id n) {
    const Id op = first + 20 * n;
    const Id generation = n + 1;
    const Id clock = n * 10000;
    return {{
        {2, StationOrder{op, MarketAction::post, Book::sell, op, 2, 4}},
        {2, FactorySample{op + 1, {}, clock}},
        {1, StationOrder{op + 2, MarketAction::fill, Book::sell, op, 1, {}, 1}},
        {2, FactorySample{op + 3, op + 1, clock + 4000}},
        {2, StationOrder{op + 4, MarketAction::cancel, Book::sell, op}},
        {2, FactorySample{op + 5, op + 1, clock + 8000}},
        {2, StationOrder{op + 6, MarketAction::post, Book::buy, op, 2, 4}},
        {2, FactorySample{op + 7, op + 1, clock + 10000}},
        {1, StationOrder{op + 8, MarketAction::fill, Book::buy, op, 1, {}, 1}},
        {3, StationOrder{op + 9, MarketAction::deposit, Book::none, {}, 2, {}, generation}},
        {2, StationOrder{op + 10, MarketAction::cancel, Book::buy, op}},
        {3, StationOrder{op + 11, MarketAction::withdraw, Book::none, {}, 2, {}, generation}},
        {1, StationOrder{op + 12, MarketAction::withdraw, Book::none, {}, 1, {}, 1}},
        {3, VesselCommand{op + 13, VesselAction::lock, generation}},
        {1, StationOrder{op + 14, MarketAction::deposit, Book::none, {}, 1, {}, 1}},
        {3, VesselCommand{op + 15, VesselAction::destroy, generation}},
        {1, Transfer{op + 16, 10, 20, 1}},
        {3, VesselCommand{op + 17, VesselAction::recover, generation}},
        {2, Transfer{op + 18, 20, 10, 1}},
        {3, VesselCommand{op + 19, VesselAction::salvage, generation + 1, generation}},
    }};
}

struct Sample {
    Clock::time_point submitted{}, received{};
    std::size_t depth{};
};
struct Lane {
    std::unique_ptr<EconomyWorker> worker;
    std::size_t next{}, pending{};
};

int measure(std::string_view connection, std::size_t width, bool smoke) {
    const std::size_t count = smoke ? 100 : 33000;
    std::array<Lane, 2> lanes;
    for (std::size_t i = 0; i < width; ++i) {
        auto opened = EconomyWorker::open(connection);
        auto *worker = std::get_if<std::unique_ptr<EconomyWorker>>(&opened);
        if (!worker) {
            std::cerr << "worker open failed\n";
            return 1;
        }
        lanes[i].worker = std::move(*worker);
        lanes[i].next = i;
    }
    std::vector<Sample> trace(count);
    std::size_t sent{}, received{};
    auto requests = cycle(0);
    const auto start = Clock::now();
    const auto due = [&] { return start + 10ms * static_cast<Id>(sent); };
    while (received < count) {
        if (sent < count && Clock::now() >= due()) {
            if (sent != 0 && sent % requests.size() == 0)
                requests = cycle(static_cast<Id>(sent / requests.size()));
            for (std::size_t i = 0; i < width; ++i) {
                const auto &request = requests[sent % requests.size()];
                auto &lane = lanes[i];
                trace[sent].submitted = Clock::now();
                if (auto error = lane.worker->submit(request.actor, request.command)) {
                    std::cerr << "admission failure seq=" << sent
                              << " error=" << static_cast<int>(*error) << '\n';
                    return 1;
                }
                trace[sent++].depth = ++lane.pending;
            }
        }
        for (std::size_t i = 0; i < width; ++i) {
            auto &lane = lanes[i];
            while (auto reply = lane.worker->poll()) {
                const auto now = Clock::now();
                if (!lane.pending || reply->operation != first + static_cast<Id>(lane.next)) {
                    std::cerr << "unexpected receipt seq=" << lane.next << '\n';
                    return 1;
                }
                if (auto *error = std::get_if<Failure>(&reply->result)) {
                    std::cerr << "transaction failure seq=" << lane.next
                              << " error=" << static_cast<int>(*error) << '\n';
                    return 1;
                }
                trace[lane.next].received = now;
                lane.next += width;
                --lane.pending;
                ++received;
            }
        }
        // Never move the next deadline after a late wake or slow transaction.
        if (received < count) {
            const auto wake = sent < count ? due() : Clock::time_point::max();
            std::this_thread::sleep_until(sent == received ? wake
                                                           : std::min(wake, Clock::now() + 100us));
        }
    }
    // Linux fixture: sample the process while both the trace and workers are
    // still resident. Keep these fields and any diagnostics out of the CSV.
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("VmHWM:") || line.starts_with("VmRSS:"))
            std::cerr << line << '\n';
    const auto ns = [start](auto time) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(time - start).count();
    };
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const auto &row = trace[i];
        std::cout << i << ',' << i % width << ',' << ns(row.submitted) << ',' << ns(row.received)
                  << ',' << row.depth << '\n';
    }
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    if (argc != 3)
        return 2;
    const std::string_view width = argv[1], mode = argv[2];
    std::string connection;
    if ((width != "1" && width != "2") || (mode != "smoke" && mode != "full") ||
        !std::getline(std::cin, connection))
        return 2;
    return measure(connection, width == "1" ? 1 : 2, mode == "smoke");
}
