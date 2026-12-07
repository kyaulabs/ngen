#include "persistence/ledger.hpp"
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
using namespace ngen::persistence;
Id number(std::string_view text) {
    Id result{};
    const auto [tail, error] = std::from_chars(text.begin(), text.end(), result);
    const auto end = text.end();
    return tail == end && error == std::errc{} ? result : 0;
}
int fail(Failure reason) {
    std::cout << "error " << static_cast<unsigned>(reason) << '\n';
    return 0;
}
void hold_reply() {
    // Fault seam belongs to the fixture, not the worker or the migration.
    if (std::getenv("NGEN_TEST_HOLD_LEDGER_REPLY"))
        (void)std::cin.get();
}
int transfer(Ledger &ledger, char **argv) {
    const auto result = ledger.transfer(
        number(argv[3]), {number(argv[4]), number(argv[5]), number(argv[6]), number(argv[7])});
    if (const auto *failure = std::get_if<Failure>(&result))
        return fail(*failure);
    const auto &receipt = std::get<Receipt>(result);
    hold_reply();
    std::cout << "ok " << receipt.operation << ' ' << receipt.debited_balance << ' '
              << receipt.credited_balance << '\n';
    return 0;
}
int next(Ledger &ledger) {
    const auto result = ledger.next_notice();
    if (const auto *failure = std::get_if<Failure>(&result))
        return fail(*failure);
    if (const auto &notice = std::get<std::optional<CreditNotice>>(result))
        std::cout << "notice " << notice->operation << ' ' << notice->account << ' '
                  << notice->amount << '\n';
    else
        std::cout << "empty\n";
    return 0;
}
int report(Outcome<std::monostate> result) {
    if (const auto *failure = std::get_if<Failure>(&result))
        return fail(*failure);
    hold_reply();
    std::cout << "ok\n";
    return 0;
}
} // namespace

int main(int argc, char **argv) try {
    if (argc < 3)
        return 2;
    const std::string_view action{argv[2]};
    auto opened = Ledger::open(argv[1]);
    if (const auto *failure = std::get_if<Failure>(&opened))
        return fail(*failure);
    auto &ledger = *std::get<std::unique_ptr<Ledger>>(opened);
    if (action == "transfer" && argc == 8)
        return transfer(ledger, argv);
    if (action == "next" && argc == 3)
        return next(ledger);
    if (action == "deliver" && argc == 6)
        return report(ledger.deliver({number(argv[3]), number(argv[4]), number(argv[5])}));
    if (action == "ack" && argc == 4)
        return report(ledger.acknowledge(number(argv[3])));
    return 2;
} catch (const std::exception &) {
    std::cerr << "durable transfer probe failed\n";
    return 1;
}
