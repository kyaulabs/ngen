#pragma once
#include "persistence/ledger.hpp"
#include <array>
#include <atomic>
#include <semaphore>
#include <thread>

namespace ngen::persistence {
// Captured by the trusted simulation owner when issuing a regional command.
// The database login identifies the writer; never refresh a queued epoch.
struct RegionFence {
    Id region{}, epoch{};
};
enum class MarketAction : std::uint8_t { post, fill, cancel, deposit, withdraw };
enum class Book : std::uint8_t { none, buy, sell };
struct StationOrder {
    Id operation{};
    MarketAction action{};
    Book book{};
    std::optional<Id> listing{}, units{};
    std::optional<Subunits> price{};
    std::optional<Id> generation{};     // Required for enrolled actors.
    std::optional<RegionFence> fence{}; // Ship deposits and withdrawals only.
};
struct StationReceipt {
    Id cursor{}, units{};
    std::optional<Id> remaining{};
    Subunits total{};
    bool operator==(const StationReceipt &) const = default;
};
enum class VesselAction : std::uint8_t { lock, destroy, recover, salvage };
enum class VesselState : std::uint8_t { live, pending, destroyed };
struct VesselCommand {
    Id operation{};
    VesselAction action{};
    Id generation{};
    std::optional<Id> wreck{};
    std::optional<RegionFence> fence{};
};
struct VesselReceipt {
    Id generation{}, units{};
    VesselState state{};
    bool operator==(const VesselReceipt &) const = default;
};
// No job means start; otherwise advance that job at the trusted clock sample.
struct FactorySample {
    Id operation{};
    std::optional<Id> job{};
    std::int64_t observed_ms{};
};
enum class ClockEvent : std::uint8_t { none, backward, capped };
struct FactoryReceipt {
    Id job{};
    std::int64_t progress_ms{}, observed_ms{}, reserved{}, issued{};
    ClockEvent clock{};
    bool operator==(const FactoryReceipt &) const = default;
};
using EconomyCommand = std::variant<Transfer, StationOrder, VesselCommand, FactorySample>;
using EconomyResult = std::variant<Receipt, StationReceipt, VesselReceipt, FactoryReceipt, Failure>;
struct Completion {
    Id actor{}, operation{};
    EconomyResult result;
};

// One authority thread owns submit/poll. Open and destroy outside simulation
// ticks: starting the connection and joining the dedicated worker can wait.
class EconomyWorker {
  public:
    static constexpr std::size_t capacity = 64;
    [[nodiscard]] static Outcome<std::unique_ptr<EconomyWorker>>
    open(std::string_view conninfo, std::thread::id owner = std::this_thread::get_id());
    ~EconomyWorker();
    EconomyWorker(const EconomyWorker &) = delete;
    EconomyWorker &operator=(const EconomyWorker &) = delete;
    // Empty means admitted, never a durable acknowledgment. Each admission
    // retains its slot until the owner consumes the corresponding completion.
    // An unavailable or uncertain result suspends admission until a new open.
    // Destruction drains admitted work, not replies; reconcile lost results
    // with the original actor, operation and arguments, never a replacement ID.
    [[nodiscard]] std::optional<Failure> submit(Id actor, EconomyCommand request) noexcept;
    [[nodiscard]] std::optional<Completion> poll() noexcept;

  private:
    EconomyWorker(std::string_view conninfo, std::thread::id owner);
    void run(std::string_view conninfo) noexcept;
    static EconomyResult execute(Ledger &ledger, Id actor, const EconomyCommand &command);
    enum class State : std::uint8_t { free, pending, complete };
    struct Slot {
        std::atomic<State> state{State::free};
        Id actor{};
        EconomyCommand request;
        EconomyResult result;
    };
    const std::thread::id owner_;
    std::array<Slot, capacity> slots_{};
    std::size_t write_{}, read_{};
    std::binary_semaphore started_{0};
    std::counting_semaphore<capacity + 1> pending_{0};
    std::atomic<bool> offline_{};
    std::jthread thread_;
};
} // namespace ngen::persistence
