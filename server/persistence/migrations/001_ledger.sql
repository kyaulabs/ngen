BEGIN;
CREATE SCHEMA ngen_ledger_v1;

CREATE TABLE ngen_ledger_v1.account (
    id bigint PRIMARY KEY CHECK (id > 0),
    owner_id bigint NOT NULL CHECK (owner_id > 0),
    balance bigint NOT NULL CHECK (balance >= 0)
);

-- One GameCredit operation. This immutable row stores the canonical request,
-- its two balanced postings (debit -amount, credit +amount), and the receipt.
CREATE TABLE ngen_ledger_v1.journal (
    operation_id bigint PRIMARY KEY CHECK (operation_id > 0),
    actor_id bigint NOT NULL CHECK (actor_id > 0),
    debit_id bigint NOT NULL REFERENCES ngen_ledger_v1.account,
    credit_id bigint NOT NULL REFERENCES ngen_ledger_v1.account,
    amount bigint NOT NULL CHECK (amount > 0),
    debit_after bigint NOT NULL CHECK (debit_after >= 0),
    credit_after bigint NOT NULL CHECK (credit_after >= 0),
    CHECK (debit_id <> credit_id)
);

CREATE TABLE ngen_ledger_v1.outbox (
    operation_id bigint PRIMARY KEY REFERENCES ngen_ledger_v1.journal,
    delivered boolean NOT NULL DEFAULT false
);
CREATE INDEX outbox_pending ON ngen_ledger_v1.outbox (operation_id) WHERE NOT delivered;

-- The consumer's persistent business effect: one credit notification per
-- operation. Delivery does not modify balances or acknowledge the outbox.
CREATE TABLE ngen_ledger_v1.inbox (
    operation_id bigint PRIMARY KEY REFERENCES ngen_ledger_v1.outbox,
    account_id bigint NOT NULL REFERENCES ngen_ledger_v1.account,
    amount bigint NOT NULL CHECK (amount > 0)
);
COMMIT;
