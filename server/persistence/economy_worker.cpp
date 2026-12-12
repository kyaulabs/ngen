#include "persistence/economy_worker.hpp"

namespace ngen::persistence {
namespace {
Id operation(const EconomyCommand &command) noexcept {
    if (const auto *payment = std::get_if<Transfer>(&command))
        return payment->operation;
    if (const auto *order = std::get_if<StationOrder>(&command))
        return order->operation;
    if (const auto *vessel = std::get_if<VesselCommand>(&command))
        return vessel->operation;
    if (const auto *sample = std::get_if<FactorySample>(&command))
        return sample->operation;
    return 0;
}
} // namespace
Outcome<std::unique_ptr<EconomyWorker>> EconomyWorker::open(std::string_view conninfo,
                                                            std::thread::id owner) try {
    if (owner == std::thread::id{} || conninfo.empty() ||
        conninfo.find('\0') != std::string_view::npos)
        return Failure::invalid;
    auto worker = std::unique_ptr<EconomyWorker>(new EconomyWorker(conninfo, owner));
    worker->started_.acquire();
    if (worker->offline_.load())
        return Failure::unavailable;
    return worker;
} catch (...) {
    return Failure::unavailable;
}
EconomyWorker::EconomyWorker(std::string_view conninfo, std::thread::id owner)
    : owner_(owner), thread_([this, conninfo] { run(conninfo); }) {}
EconomyWorker::~EconomyWorker() {
    // One additional wake after the last submission. The worker drains all
    // admitted requests before reaching a non-pending slot and joining.
    pending_.release();
}
std::optional<Failure> EconomyWorker::submit(Id actor, EconomyCommand request) noexcept {
    if (std::this_thread::get_id() != owner_ || actor <= 0 || operation(request) <= 0)
        return Failure::invalid;
    if (offline_.load(std::memory_order_acquire))
        return Failure::unavailable;
    auto &slot = slots_[write_];
    if (slot.state.load(std::memory_order_relaxed) != State::free)
        return Failure::busy;
    slot.actor = actor;
    slot.request = request;
    slot.state.store(State::pending, std::memory_order_release);
    write_ = (write_ + 1) % capacity;
    pending_.release();
    return {};
}
std::optional<Completion> EconomyWorker::poll() noexcept {
    if (std::this_thread::get_id() != owner_)
        return {};
    auto &slot = slots_[read_];
    if (slot.state.load(std::memory_order_acquire) != State::complete)
        return {};
    Completion reply{slot.actor, operation(slot.request), slot.result};
    slot.state.store(State::free, std::memory_order_relaxed);
    read_ = (read_ + 1) % capacity;
    return reply;
}
void EconomyWorker::run(std::string_view conninfo) noexcept {
    auto opened = Ledger::open(conninfo);
    auto *ledger = std::get_if<std::unique_ptr<Ledger>>(&opened);
    offline_.store(!ledger);
    started_.release(); // The caller's borrowed conninfo is no longer needed.
    if (!ledger)
        return;
    for (std::size_t next = 0;; next = (next + 1) % capacity) {
        pending_.acquire();
        auto &slot = slots_[next];
        if (slot.state.load(std::memory_order_acquire) != State::pending)
            return;
        slot.result = Failure::unavailable;
        if (*ledger) {
            try {
                slot.result = execute(**ledger, slot.actor, slot.request);
            } catch (...) {
                slot.result = Failure::uncertain;
            }
            if (const auto *failure = std::get_if<Failure>(&slot.result);
                failure && (*failure == Failure::unavailable || *failure == Failure::uncertain)) {
                // Never run the queued suffix on a replacement connection.
                offline_.store(true, std::memory_order_release);
                ledger->reset();
            }
        }
        slot.state.store(State::complete, std::memory_order_release);
    }
}
} // namespace ngen::persistence
