#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>

namespace ngen::persistence {
using Id = std::int64_t;
using Subunits = std::int64_t;

struct Transfer {
    Id operation{}, debit{}, credit{};
    Subunits amount{};
};
struct Receipt {
    Id operation{};
    Subunits debited_balance{}, credited_balance{};
    bool operator==(const Receipt &) const = default;
};
struct CreditNotice {
    Id operation{}, account{};
    Subunits amount{};
};
enum class Failure : std::uint8_t {
    invalid,
    denied,
    conflict,
    insufficient,
    overflow,
    busy,
    unavailable,
    uncertain,
    stale,
    empty,
    active,
    finished
};
template <class T> using Outcome = std::variant<T, Failure>;

// Synchronous on one dedicated persistence worker; never call on a flight or
// rules tick. Connections and credentials are chosen by trusted composition.
class Ledger {
  public:
    [[nodiscard]] static Outcome<std::unique_ptr<Ledger>> open(std::string_view conninfo);
    ~Ledger();
    Ledger(const Ledger &) = delete;
    Ledger &operator=(const Ledger &) = delete;
    // Actor comes from the authority, not from the client request. Credit
    // amounts are positive GameCredit subunits. Retry uncertain outcomes with
    // the same actor, operation and request, including across worker restarts.
    [[nodiscard]] Outcome<Receipt> transfer(Id actor, Transfer request);
    // The committed credit notice remains available until acknowledged. This
    // is an internal, at-least-once relay, not a client subscription.
    [[nodiscard]] Outcome<std::optional<CreditNotice>> next_notice();
    [[nodiscard]] Outcome<std::monostate> deliver(CreditNotice notice);
    [[nodiscard]] Outcome<std::monostate> acknowledge(Id operation);

  private:
    friend class EconomyWorker;
    struct Impl;
    explicit Ledger(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace ngen::persistence
