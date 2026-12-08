#include "persistence/ledger.hpp"
#include <array>
#include <limits>
#include <pqxx/pqxx>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace ngen::persistence {
namespace {
void configure(pqxx::work &tx) {
    tx.exec("SET LOCAL lock_timeout = '2s'; SET LOCAL statement_timeout = '4s'; "
            "SET LOCAL idle_in_transaction_session_timeout = '5s'; "
            "SET LOCAL synchronous_commit = on; SET LOCAL search_path = pg_catalog");
}

Failure classify(const pqxx::failure &failure) {
    const auto code = failure.sqlstate();
    if (code == "NG001") // The optional market reserves part of the account balance.
        return Failure::insufficient;
    if (code == "55P03" || code == "57014" || code == "40P01" || code == "40001")
        return Failure::busy;
    return Failure::unavailable;
}

struct Account {
    Id owner;
    Subunits balance;
};
Account account(const pqxx::row_ref &row) {
    return {row["owner_id"].as<Id>(), row["balance"].as<Subunits>()};
}

Outcome<Receipt> transfer_in(pqxx::work &tx, Id actor, Transfer request) {
    // Negative one-key advisory lock IDs belong to this adapter in this DB.
    // READ COMMITTED sees a racing operation's receipt after the lock is taken.
    tx.exec("SELECT pg_catalog.pg_advisory_xact_lock($1::bigint)",
            pqxx::params{-request.operation});
    const auto stored = tx.exec("SELECT actor_id, debit_id, credit_id, amount, "
                                "debit_after, credit_after FROM ngen_ledger_v1.journal "
                                "WHERE operation_id = $1",
                                pqxx::params{request.operation});
    if (!stored.empty()) {
        const auto row = stored.one_row();
        if (row["actor_id"].as<Id>() != actor)
            return Failure::denied;
        if (row["debit_id"].as<Id>() != request.debit ||
            row["credit_id"].as<Id>() != request.credit ||
            row["amount"].as<Subunits>() != request.amount)
            return Failure::conflict;
        return Receipt{request.operation, row["debit_after"].as<Subunits>(),
                       row["credit_after"].as<Subunits>()};
    }

    // All writers lock immutable account IDs in the same order, even when
    // opposing transfers use different operation IDs.
    const auto rows = tx.exec("SELECT id, owner_id, balance FROM ngen_ledger_v1.account "
                              "WHERE id IN ($1, $2) ORDER BY id FOR UPDATE",
                              pqxx::params{request.debit, request.credit});
    if (rows.size() != 2)
        return Failure::denied;
    const auto debit_first = rows[0]["id"].as<Id>() == request.debit;
    const auto debit = account(rows[debit_first ? 0 : 1]);
    const auto credit = account(rows[debit_first ? 1 : 0]);
    if (debit.owner != actor)
        return Failure::denied;
    if (debit.balance < request.amount)
        return Failure::insufficient;
    if (credit.balance > std::numeric_limits<Subunits>::max() - request.amount)
        return Failure::overflow;

    const Receipt receipt{request.operation, debit.balance - request.amount,
                          credit.balance + request.amount};
    const auto update_account = [&](Id id, Subunits balance) {
        return tx.exec("UPDATE ngen_ledger_v1.account SET balance = $2 WHERE id = $1",
                       pqxx::params{id, balance})
                   .affected_rows() == 1;
    };
    if (!update_account(request.debit, receipt.debited_balance) ||
        !update_account(request.credit, receipt.credited_balance))
        return Failure::unavailable;
    tx.exec("INSERT INTO ngen_ledger_v1.journal (operation_id, actor_id, debit_id, credit_id, "
            "amount, debit_after, credit_after) VALUES ($1, $2, $3, $4, $5, $6, $7)",
            pqxx::params{request.operation, actor, request.debit, request.credit, request.amount,
                         receipt.debited_balance, receipt.credited_balance})
        .no_rows();
    tx.exec("INSERT INTO ngen_ledger_v1.outbox (operation_id) VALUES ($1)",
            pqxx::params{request.operation})
        .no_rows();
    return receipt;
}

// One attempt per call. Drop a failed transaction, and treat loss at COMMIT
// conservatively. The caller retries the same operation on a fresh worker.
template <class T, class Work> Outcome<T> transaction(pqxx::connection &connection, Work work) {
    bool committing{};
    try {
        pqxx::work tx(connection);
        configure(tx);
        const auto outcome = work(tx);
        if (std::holds_alternative<T>(outcome)) {
            committing = true;
            tx.commit();
        }
        return outcome;
    } catch (const pqxx::failure &failure) {
        return committing ? Failure::uncertain : classify(failure);
    } catch (const std::exception &) {
        return committing ? Failure::uncertain : Failure::unavailable;
    }
}
} // namespace

struct Ledger::Impl {
    explicit Impl(std::string_view conninfo)
        : connection(std::string{conninfo}, std::array{std::pair{"connect_timeout", "3"}}) {}
    pqxx::connection connection;
    std::thread::id owner{std::this_thread::get_id()};
};
Ledger::Ledger(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Ledger::~Ledger() = default;
Outcome<std::unique_ptr<Ledger>> Ledger::open(std::string_view conninfo) try {
    if (conninfo.empty() || conninfo.find('\0') != std::string_view::npos)
        return Failure::invalid;
    auto impl = std::make_unique<Impl>(conninfo);
    {
        pqxx::work tx(impl->connection);
        configure(tx);
        if (tx.exec("SHOW fsync").one_row()[0].as<std::string>() != "on")
            return Failure::unavailable;
    }
    return std::unique_ptr<Ledger>(new Ledger(std::move(impl)));
} catch (const std::exception &) {
    return Failure::unavailable;
}
Outcome<Receipt> Ledger::transfer(Id actor, Transfer request) {
    if (impl_->owner != std::this_thread::get_id() || actor <= 0 || request.operation <= 0 ||
        request.debit <= 0 || request.credit <= 0 || request.debit == request.credit ||
        request.amount <= 0)
        return Failure::invalid;
    return transaction<Receipt>(impl_->connection,
                                [=](pqxx::work &tx) { return transfer_in(tx, actor, request); });
}

Outcome<std::optional<CreditNotice>> Ledger::next_notice() {
    if (impl_->owner != std::this_thread::get_id())
        return Failure::invalid;
    return transaction<std::optional<CreditNotice>>(
        impl_->connection, [](pqxx::work &tx) -> Outcome<std::optional<CreditNotice>> {
            const auto result =
                tx.exec("SELECT o.operation_id, j.credit_id, j.amount FROM ngen_ledger_v1.outbox o "
                        "JOIN ngen_ledger_v1.journal j USING (operation_id) WHERE NOT o.delivered "
                        "ORDER BY o.operation_id LIMIT 1");
            if (result.empty())
                return std::optional<CreditNotice>{};
            const auto row = result.one_row();
            return std::optional{
                CreditNotice{row[0].as<Id>(), row[1].as<Id>(), row[2].as<Subunits>()}};
        });
}

Outcome<std::monostate> Ledger::deliver(CreditNotice notice) {
    if (impl_->owner != std::this_thread::get_id() || notice.operation <= 0 ||
        notice.account <= 0 || notice.amount <= 0)
        return Failure::invalid;
    return transaction<
        std::monostate>(impl_->connection, [notice](pqxx::work &tx) -> Outcome<std::monostate> {
        const auto matches = tx.exec(
            "SELECT 1 FROM ngen_ledger_v1.journal j JOIN ngen_ledger_v1.outbox o "
            "USING (operation_id) WHERE j.operation_id = $1 AND j.credit_id = $2 AND j.amount = $3",
            pqxx::params{notice.operation, notice.account, notice.amount});
        if (matches.empty())
            return Failure::denied;
        tx.exec("INSERT INTO ngen_ledger_v1.inbox (operation_id, account_id, amount) "
                "VALUES ($1, $2, $3) ON CONFLICT (operation_id) DO NOTHING",
                pqxx::params{notice.operation, notice.account, notice.amount})
            .no_rows();
        return std::monostate{};
    });
}

Outcome<std::monostate> Ledger::acknowledge(Id operation) {
    if (impl_->owner != std::this_thread::get_id() || operation <= 0)
        return Failure::invalid;
    return transaction<std::monostate>(
        impl_->connection, [operation](pqxx::work &tx) -> Outcome<std::monostate> {
            const auto result =
                tx.exec("UPDATE ngen_ledger_v1.outbox SET delivered = true WHERE operation_id = $1 "
                        "AND EXISTS (SELECT 1 FROM ngen_ledger_v1.inbox WHERE operation_id = $1) "
                        "RETURNING operation_id",
                        pqxx::params{operation});
            if (result.empty())
                return Failure::denied;
            return std::monostate{};
        });
}
} // namespace ngen::persistence
