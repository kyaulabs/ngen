#include "persistence/ledger.hpp"
#include "persistence/economy_worker.hpp"
#include <array>
#include <limits>
#include <pqxx/pqxx>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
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
    if (code == "NG002") // An enrolled vessel requires its regional writer.
        return Failure::denied;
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

Failure refusal(std::string_view status) {
    if (status == "invalid")
        return Failure::invalid;
    if (status == "denied")
        return Failure::denied;
    if (status == "stale")
        return Failure::stale;
    if (status == "empty")
        return Failure::empty;
    if (status == "active")
        return Failure::active;
    if (status == "finished")
        return Failure::finished;
    if (status == "conflict")
        return Failure::conflict;
    if (status == "insufficient")
        return Failure::insufficient;
    if (status == "overflow")
        return Failure::overflow;
    return Failure::unavailable;
}

EconomyResult station_result(const pqxx::result &rows) {
    const auto row = rows.one_row();
    const auto status = row[0].as<std::string>();
    if (status != "ok")
        return refusal(status);
    return StationReceipt{row[1].as<Id>(), row[2].as<Id>(), row[3].as<std::optional<Id>>(),
                          row[4].as<Subunits>()};
}

EconomyResult apply(pqxx::work &tx, Id actor, const StationOrder &order) {
    constexpr std::array actions{"post", "fill", "cancel", "deposit", "withdraw"};
    const auto action = static_cast<std::size_t>(order.action);
    if (action >= actions.size() || order.book > Book::sell)
        return Failure::invalid;
    if (order.fence) {
        if ((order.action != MarketAction::deposit && order.action != MarketAction::withdraw) ||
            order.book != Book::none || order.listing || order.price || !order.generation)
            return Failure::invalid;
        return station_result(
            tx.exec("SELECT r->>'status', r->>'cursor', r->>'units', r->>'remaining', r->>'total' "
                    "FROM ngen_region_v1.apply($1,$2,$3,$4,$5,$6,$7) AS f(r)",
                    pqxx::params{order.fence->region, order.fence->epoch, order.operation, actor,
                                 actions[action], order.generation, order.units}));
    }
    std::optional<std::string_view> side;
    if (order.book != Book::none)
        side = order.book == Book::buy ? "buy" : "sell";
    pqxx::params args{order.operation, actor,       actions[action], side,
                      order.listing,   order.units, order.price};
    if (order.generation)
        args.append(*order.generation);
    const auto rows = tx.exec(
        order.generation
            ? "SELECT r->>'status', r->>'cursor', r->>'units', r->>'remaining', r->>'total' "
              "FROM ngen_lifecycle_v1.trade($1,$2,$3,$4,$5,$6,$7,$8) AS f(r)"
            : "SELECT r->>'status', r->>'cursor', r->>'units', r->>'remaining', r->>'total' "
              "FROM ngen_market_v1.apply($1,$2,$3,$4,$5,$6,$7) AS f(r)",
        args);
    return station_result(rows);
}

EconomyResult apply(pqxx::work &tx, Id actor, const VesselCommand &command) {
    constexpr std::array actions{"lock", "destroy", "recover", "salvage"};
    const auto action = static_cast<std::size_t>(command.action);
    if (action >= actions.size())
        return Failure::invalid;
    pqxx::params args{command.operation, actor, actions[action], command.generation, command.wreck};
    if (command.fence) {
        args.append(command.fence->region);
        args.append(command.fence->epoch);
    }
    const auto rows =
        tx.exec(command.fence ? "SELECT r->>'status', r->>'generation', r->>'units', r->>'state' "
                                "FROM ngen_region_v1.apply($6,$7,$1,$2,$3,$4,$5) AS f(r)"
                              : "SELECT r->>'status', r->>'generation', r->>'units', r->>'state' "
                                "FROM ngen_lifecycle_v1.apply($1,$2,$3,$4,$5) AS f(r)",
                args);
    const auto row = rows.one_row();
    const auto status = row[0].as<std::string>();
    if (status != "ok")
        return refusal(status);
    const auto state = row[3].as<std::string>();
    VesselReceipt receipt{row[1].as<Id>(), row[2].as<Id>()};
    if (state == "pending")
        receipt.state = VesselState::pending;
    else if (state == "destroyed")
        receipt.state = VesselState::destroyed;
    else if (state != "live")
        return Failure::unavailable;
    return receipt;
}

EconomyResult apply(pqxx::work &tx, Id actor, FactorySample sample) {
    const auto rows = tx.exec(
        "SELECT r->>'status', r->>'job', r->>'progress_ms', r->>'observed_ms', r->>'reserved', "
        "r->>'issued', r->>'clock_event' FROM ngen_industry_v1.apply($1,$2,$3,$4,$5) AS f(r)",
        pqxx::params{sample.operation, actor, sample.job ? "advance" : "start", sample.job,
                     sample.observed_ms});
    const auto row = rows.one_row();
    const auto status = row[0].as<std::string>();
    if (status != "ok")
        return refusal(status);
    const auto event = row[6].as<std::string>();
    FactoryReceipt receipt{row[1].as<Id>(), row[2].as<std::int64_t>(), row[3].as<std::int64_t>(),
                           row[4].as<std::int64_t>(), row[5].as<std::int64_t>()};
    if (event == "backward")
        receipt.clock = ClockEvent::backward;
    else if (event == "capped")
        receipt.clock = ClockEvent::capped;
    else if (event != "none")
        return Failure::unavailable;
    return receipt;
}

// One attempt per call. Drop a failed transaction, and treat loss at COMMIT
// conservatively. The caller retries the same operation on a fresh worker.
template <class Work>
std::invoke_result_t<Work, pqxx::work &> transaction(pqxx::connection &connection, Work work) {
    bool committing{};
    try {
        pqxx::work tx(connection);
        configure(tx);
        const auto outcome = work(tx);
        if (!std::holds_alternative<Failure>(outcome)) {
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
    return transaction(impl_->connection,
                       [=](pqxx::work &tx) { return transfer_in(tx, actor, request); });
}

EconomyResult EconomyWorker::execute(Ledger &ledger, Id actor, const EconomyCommand &command) {
    if (const auto *transfer = std::get_if<Transfer>(&command))
        return std::visit([](auto value) -> EconomyResult { return value; },
                          ledger.transfer(actor, *transfer));
    return transaction(ledger.impl_->connection, [&](pqxx::work &tx) {
        if (const auto *order = std::get_if<StationOrder>(&command))
            return apply(tx, actor, *order);
        if (const auto *vessel = std::get_if<VesselCommand>(&command))
            return apply(tx, actor, *vessel);
        return apply(tx, actor, std::get<FactorySample>(command));
    });
}
Outcome<std::optional<CreditNotice>> Ledger::next_notice() {
    if (impl_->owner != std::this_thread::get_id())
        return Failure::invalid;
    return transaction(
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
    return transaction(impl_->connection, [notice](pqxx::work &tx) -> Outcome<std::monostate> {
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
    return transaction(impl_->connection, [operation](pqxx::work &tx) -> Outcome<std::monostate> {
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
