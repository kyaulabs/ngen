#include "persistence/economy_worker.hpp"
#include "fleet/support.hpp"
#include "simulation/simulation.hpp"
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {
using namespace ngen::persistence;
std::string read_line() {
    std::string line;
    std::getline(std::cin, line);
    return line;
}
std::unique_ptr<EconomyWorker> open_worker() {
    auto opened = EconomyWorker::open(read_line());
    REQUIRE(std::holds_alternative<std::unique_ptr<EconomyWorker>>(opened));
    return std::get<std::unique_ptr<EconomyWorker>>(std::move(opened));
}
Completion next_reply(EconomyWorker &worker) {
    using namespace std::chrono_literals;
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto result = worker.poll())
            return *result;
        std::this_thread::yield();
    }
    FAIL("no worker completion");
}
} // namespace

TEST_CASE("bounded worker returns committed transfers and historical retries in order",
          "[payments]") {
    auto worker = open_worker();
    REQUIRE_FALSE(worker->poll());
    constexpr Id limit = EconomyWorker::capacity;
    for (int repeat = 0; repeat < 3; ++repeat) {
        for (Id op = 1; op <= limit; ++op) {
            const bool forward = op % 2 != 0;
            Transfer move{op, forward ? 10 : 20, forward ? 20 : 10, 1};
            REQUIRE_FALSE(worker->submit(forward ? 1 : 2, move));
        }
        REQUIRE(worker->submit(1, Transfer{500, 10, 20, 1}) == Failure::busy);
        for (Id op = 1; op <= limit; ++op) {
            const auto reply = next_reply(*worker);
            REQUIRE(reply.operation == op);
            REQUIRE(reply.actor == (op % 2 ? 1 : 2));
            const auto expected = op % 2 ? Receipt{op, 99, 36} : Receipt{op, 35, 100};
            REQUIRE(std::get<Receipt>(reply.result) == expected);
        }
    }
    REQUIRE_FALSE(worker->submit(1, Transfer{1, 10, 20, 2}));
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::conflict);
    REQUIRE_FALSE(worker->submit(2, Transfer{1, 10, 20, 1}));
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::denied);
}

namespace {
void step_under_load(EconomyWorker &worker, Failure expected) {
    ngen::Simulation sim;
    auto entity = std::get<ngen::Entity>(sim.create());
    for (std::uint64_t tick = 1; tick <= 600; ++tick) {
        for (int i = 0; i < 1000; ++i) {
            if (worker.submit(1, Transfer{5000 + i, 10, 20, 1}) != expected || worker.poll())
                FAIL("admitted work or published a receipt while suspended");
        }
        auto submitted = sim.submit({ngen::Tick{tick}, tick, entity, {1}});
        REQUIRE(std::holds_alternative<std::monostate>(submitted));
        REQUIRE(std::get<ngen::Snapshot>(sim.step()).tick().value == tick);
    }
    REQUIRE(sim.snapshot().poses()[0].position.value == 600);
}
} // namespace

TEST_CASE("simulation advances while a pending commit loses the database", "[outage]") {
    auto worker = open_worker();
    constexpr Id limit = EconomyWorker::capacity;
    REQUIRE_FALSE(worker->submit(1, Transfer{1000, 10, 20, 1}));
    REQUIRE_FALSE(worker->submit(2, StationOrder{1001, MarketAction::post, Book::sell, 1, 4, 4}));
    REQUIRE_FALSE(worker->submit(3, VesselCommand{1002, VesselAction::lock, 1}));
    REQUIRE_FALSE(worker->submit(2, FactorySample{1003, {}, 1000}));
    for (Id op = 1004; op < 1000 + limit; ++op)
        REQUIRE_FALSE(worker->submit(1, Transfer{op, 10, 20, 1}));
    REQUIRE(read_line() == "blocked");
    step_under_load(*worker, Failure::busy);
    std::cerr << "ticks=600 rejected=600000\n";
    REQUIRE(read_line() == "stopped");
    for (Id op = 1000; op < 1000 + limit; ++op) {
        const auto reply = next_reply(*worker);
        REQUIRE(reply.operation == op);
        auto failure = std::get<Failure>(reply.result);
        REQUIRE(failure == (op == 1000 ? Failure::uncertain : Failure::unavailable));
    }
    REQUIRE(worker->submit(1, Transfer{1000, 10, 20, 1}) == Failure::unavailable);
    step_under_load(*worker, Failure::unavailable);
    std::cout << "offline_ticks=600 rejected=600000 worker_bytes=" << sizeof(EconomyWorker) << '\n';
}

TEST_CASE("generation-bound fills share the worker with transfers", "[market]") {
    auto worker = open_worker();
    const StationOrder post{2000, MarketAction::post, Book::sell, 1, 4, 4};
    const StationOrder fill{2001, MarketAction::fill, Book::sell, 1, 2, {}, 1};
    const StationOrder cancel{2002, MarketAction::cancel, Book::sell, 1};
    REQUIRE_FALSE(worker->submit(2, post));
    auto stale = fill;
    stale.generation = 2;
    REQUIRE_FALSE(worker->submit(1, stale));
    REQUIRE_FALSE(worker->submit(1, fill));
    REQUIRE_FALSE(worker->submit(2, cancel));
    REQUIRE_FALSE(worker->submit(1, fill));
    REQUIRE_FALSE(worker->submit(1, Transfer{2001, 10, 20, 7}));
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result).remaining == 4);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::stale);
    const auto paid = std::get<StationReceipt>(next_reply(*worker).result);
    REQUIRE(paid.total == 8);
    REQUIRE(paid.units == 2);
    REQUIRE(paid.remaining == 2);
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result).units == 2);
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result) == paid);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::conflict);
}

TEST_CASE("a loss fences cargo until an empty starter recovers a wreck once", "[vessel]") {
    auto worker = open_worker();
    // Map the observed fighter to the fixture's cargo-bearing actor 3 only.
    Id operation{}, generation{};
    REQUIRE(static_cast<bool>(std::cin >> operation >> generation));
    const VesselCommand lock{3000, VesselAction::lock, generation};
    const VesselCommand destroy{operation, VesselAction::destroy, generation};
    const StationOrder deposit{3001, MarketAction::deposit, Book::none, {}, 2, {}, 1};
    const VesselCommand take{3005, VesselAction::salvage, 2, 1};
    for (std::size_t i = 1; i < EconomyWorker::capacity; ++i)
        REQUIRE_FALSE(worker->submit(3, lock));
    REQUIRE_FALSE(worker->submit(3, deposit));
    REQUIRE(worker->submit(3, destroy) == Failure::busy);
    const VesselReceipt pending{1, 0, VesselState::pending};
    REQUIRE(std::get<VesselReceipt>(next_reply(*worker).result) == pending);
    REQUIRE_FALSE(worker->submit(3, destroy));
    REQUIRE(worker->submit(3, destroy) == Failure::busy);
    for (std::size_t i = 2; i < EconomyWorker::capacity; ++i)
        REQUIRE(std::get<VesselReceipt>(next_reply(*worker).result) == pending);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::stale);
    const VesselReceipt loss{1, 2, VesselState::destroyed};
    const auto reply = next_reply(*worker);
    REQUIRE(reply.operation == operation);
    REQUIRE(std::get<VesselReceipt>(reply.result) == loss);
    REQUIRE_FALSE(worker->submit(3, VesselCommand{3003, VesselAction::recover, 1}));
    REQUIRE_FALSE(worker->submit(3, take));
    REQUIRE_FALSE(worker->submit(3, take));
    REQUIRE_FALSE(worker->submit(3, VesselCommand{3006, VesselAction::salvage, 2, 1}));
    auto current = deposit;
    current.generation = 2;
    REQUIRE_FALSE(worker->submit(3, current));
    REQUIRE_FALSE(worker->submit(3, destroy)); // Replay after recovery and salvage.
    const VesselReceipt starter{2, 0, VesselState::live};
    const VesselReceipt claimed{2, 2, VesselState::live};
    for (auto expected : {starter, claimed, claimed})
        REQUIRE(std::get<VesselReceipt>(next_reply(*worker).result) == expected);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::empty);
    const auto moved = std::get<StationReceipt>(next_reply(*worker).result);
    REQUIRE_FALSE(moved.remaining);
    REQUIRE(moved.units == 2);
    REQUIRE(std::get<VesselReceipt>(next_reply(*worker).result) == loss);
    REQUIRE_FALSE(worker->poll());
}

TEST_CASE("refusing an unfenced ship command keeps the global station worker online",
          "[region-legacy]") {
    auto worker = open_worker();
    REQUIRE_FALSE(worker->submit(3, VesselCommand{915, VesselAction::lock, 2}));
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::denied);
    REQUIRE_FALSE(worker->submit(1, StationOrder{916, MarketAction::post, Book::sell, 2, 1, 4, 1}));
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result).remaining == 1);
    REQUIRE_FALSE(
        worker->submit(1, StationOrder{917, MarketAction::cancel, Book::sell, 2, {}, {}, 1}));
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result).units == 1);
}

TEST_CASE("the regional worker carries the issued epoch through a queued vessel change",
          "[region-vessel]") {
    auto worker = open_worker();
    VesselCommand lock{912, VesselAction::lock, 2, {}, RegionFence{7, 2}};
    REQUIRE_FALSE(worker->submit(3, lock));
    lock.fence = RegionFence{7, 5};
    REQUIRE_FALSE(worker->submit(3, lock));
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::stale);
    REQUIRE(std::get<VesselReceipt>(next_reply(*worker).result) ==
            VesselReceipt{2, 0, VesselState::pending});
}

TEST_CASE("regional cargo keeps both the fence and the exact station request", "[region-cargo]") {
    auto worker = open_worker();
    StationOrder move{913, MarketAction::deposit, Book::none, {}, 1, {}, 1, RegionFence{7, 2}};
    REQUIRE_FALSE(worker->submit(1, move));
    move.fence = RegionFence{7, 5};
    REQUIRE_FALSE(worker->submit(1, move));
    REQUIRE_FALSE(worker->submit(1, move));
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::stale);
    const auto moved = std::get<StationReceipt>(next_reply(*worker).result);
    REQUIRE(moved.units == 1);
    REQUIRE(std::get<StationReceipt>(next_reply(*worker).result) == moved);
    move.operation = 914;
    move.action = MarketAction::withdraw;
    move.listing = 1;
    REQUIRE_FALSE(worker->submit(1, move));
    move.listing.reset();
    move.generation.reset();
    REQUIRE_FALSE(worker->submit(1, move));
    move.generation = 1;
    move.action = MarketAction::post;
    REQUIRE_FALSE(worker->submit(1, move));
    for (int i = 0; i < 3; ++i)
        REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::invalid);
}

TEST_CASE("capped production reserves shared stock and issues one part", "[industry]") {
    auto worker = open_worker();
    REQUIRE_FALSE(worker->submit(3, FactorySample{4000, {}, 1000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4001, {}, 1001}));
    const StationOrder withdraw{4002, MarketAction::withdraw, Book::none, {}, 5, {}, 2};
    REQUIRE_FALSE(worker->submit(3, withdraw));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4003, 4000, 50000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4004, 4000, 2000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4005, 4000, 54000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4006, 4000, 56000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4006, 4000, 56000}));
    REQUIRE_FALSE(worker->submit(3, FactorySample{4007, 4000, 56000}));
    REQUIRE(std::get<FactoryReceipt>(next_reply(*worker).result).reserved == 3);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::active);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::insufficient);
    const FactoryReceipt gap{4000, 4000, 50000, 3, 0, ClockEvent::capped};
    const FactoryReceipt backward{4000, 4000, 50000, 3, 0, ClockEvent::backward};
    const FactoryReceipt partial{4000, 8000, 54000, 3, 0};
    const FactoryReceipt done{4000, 10000, 56000, 0, 1};
    for (auto expected : {gap, backward, partial, done, done})
        REQUIRE(std::get<FactoryReceipt>(next_reply(*worker).result) == expected);
    REQUIRE(std::get<Failure>(next_reply(*worker).result) == Failure::finished);
}

TEST_CASE("industry follows durable observations while delivery waits for a destination boundary",
          "[regional-industry]") {
    using namespace std::chrono_literals;
    using ngen::fleet::Arrival;
    using ngen::region::Scale;
    auto worker = open_worker();
    Id job = 6000;
    for (auto scale : {Scale::full, Scale::half, Scale::quarter}) {
        ngen::region::Clock clock(scale);
        ngen::fleet::Destination port;
        const auto base = (job - 6000) * 2000;
        const auto sample = [&](FactorySample request) {
            REQUIRE_FALSE(worker->submit(2, request));
            return std::get<FactoryReceipt>(next_reply(*worker).result);
        };
        REQUIRE(sample({job, {}, base}).reserved == 3);
        std::int64_t between_steps{};
        for (auto now = 1ms; now <= 10s; now += 1ms) {
            const auto before = clock.published();
            if (std::get<bool>(clock.begin(now))) {
                const auto stamp = std::get<ngen::region::Time>(clock.finish(now));
                REQUIRE_FALSE(port.advance(stamp, Arrival::none));
            }
            // Observe committed progress outside flight and rule ticks.
            if (now.count() % 2000 == 0) {
                const FactorySample request{job + now.count() / 2000, job, base + now.count()};
                const auto receipt = sample(request);
                REQUIRE(receipt.progress_ms == now.count());
                REQUIRE(receipt.issued == (now == 10s ? 1 : 0));
                REQUIRE(sample(request) == receipt);
            } else if (now == 2001ms) {
                between_steps = sample({job + 6, job, base + now.count()}).progress_ms;
                REQUIRE(clock.published() == before);
            }
        }
        REQUIRE(between_steps == 2001);
        const auto completed = clock.published().flight.value;
        CHECK(completed == (scale == Scale::full ? 600U : scale == Scale::half ? 300U : 150U));
        CHECK(port.state().hull == 80 + completed / 60);
        // The first offer after commit is refused. Retry explicitly at a rule
        // boundary. No full-speed delivery or retained request in a slow region.
        for (auto now = 10001ms; now <= 12s; now += 1ms) {
            if (!std::get<bool>(clock.begin(now)))
                continue;
            const auto stamp = std::get<ngen::region::Time>(clock.finish(now));
            const auto result = port.advance(stamp, Arrival::supply);
            if (stamp.flight.value % 60 == 0) {
                REQUIRE_FALSE(result);
                break;
            }
            REQUIRE(result == ngen::Error::busy);
            REQUIRE(port.state().parts == 0);
        }
        CHECK(port.state().parts == 1);
        CHECK(clock.published().flight.value == completed - completed % 60 + 60);
        job += 10;
    }
}

TEST_CASE("only the owner admits work and shutdown drains accepted commands", "[drain]") {
    auto worker = open_worker();
    const Transfer transfer{5000, 10, 20, 1};
    std::optional<Failure> refused;
    std::jthread wrong_thread([&] { refused = worker->submit(1, transfer); });
    wrong_thread.join();
    REQUIRE(refused == Failure::invalid);
    REQUIRE(worker->submit(0, transfer) == Failure::invalid);
    REQUIRE(worker->submit(1, Transfer{}) == Failure::invalid);
    REQUIRE_FALSE(worker->submit(1, transfer));
    REQUIRE_FALSE(worker->submit(2, Transfer{5001, 20, 10, 1}));
    // Both results intentionally left unread. The fixture checks the journal.
}

TEST_CASE("the owner reopens and resolves the original operation after restart", "[reopen]") {
    const auto owner = std::this_thread::get_id();
    const auto connection = read_line();
    Outcome<std::unique_ptr<EconomyWorker>> result;
    std::jthread setup([&] { result = EconomyWorker::open(connection, owner); });
    setup.join();
    auto worker = std::get<std::unique_ptr<EconomyWorker>>(std::move(result));
    for (int i = 0; i < 2; ++i) {
        REQUIRE_FALSE(worker->submit(1, Transfer{1000, 10, 20, 1}));
        const Receipt expected{1000, 99, 36};
        REQUIRE(std::get<Receipt>(next_reply(*worker).result) == expected);
    }
}
