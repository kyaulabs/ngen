BEGIN;
CREATE SCHEMA ngen_market_v1;

-- One station, one fungible resource, one pair of stock locations and one
-- existing GameCredit account per admitted actor. Provision only as owner.
CREATE TABLE ngen_market_v1.inventory (
    actor bigint PRIMARY KEY CHECK (actor > 0),
    account bigint NOT NULL UNIQUE REFERENCES ngen_ledger_v1.account,
    station bigint NOT NULL CHECK (station >= 0),
    vessel bigint NOT NULL CHECK (vessel >= 0),
    CHECK (station::numeric + vessel <= 9223372036854775807)
);
CREATE TABLE ngen_market_v1.listing (
    side text NOT NULL CHECK (side IN ('buy', 'sell')),
    listing bigint NOT NULL CHECK (listing > 0),
    maker bigint NOT NULL REFERENCES ngen_market_v1.inventory,
    price bigint NOT NULL CHECK (price > 0),
    remaining bigint NOT NULL CHECK (remaining >= 0),
    state text NOT NULL CHECK (state IN ('open', 'filled', 'cancelled')),
    PRIMARY KEY (side, listing),
    CHECK ((state = 'open') = (remaining > 0))
);
CREATE INDEX open_listing_maker ON ngen_market_v1.listing (maker, side) WHERE state = 'open';
CREATE VIEW ngen_market_v1.buy_orders AS
    SELECT listing, remaining, price FROM ngen_market_v1.listing WHERE side = 'buy' AND state = 'open';
CREATE VIEW ngen_market_v1.sell_orders AS
    SELECT listing, remaining, price FROM ngen_market_v1.listing WHERE side = 'sell' AND state = 'open';

CREATE TABLE ngen_market_v1.head (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    cursor bigint NOT NULL DEFAULT 0 CHECK (cursor >= 0)
);
INSERT INTO ngen_market_v1.head DEFAULT VALUES;
CREATE TABLE ngen_market_v1.history (
    cursor bigint PRIMARY KEY CHECK (cursor > 0),
    operation_id bigint NOT NULL UNIQUE CHECK (operation_id > 0),
    request jsonb NOT NULL,
    receipt jsonb NOT NULL
);

CREATE FUNCTION ngen_market_v1.reserved_cash(p_account bigint) RETURNS numeric
LANGUAGE sql STABLE SET search_path = pg_catalog, pg_temp AS $$
    SELECT coalesce(sum(l.remaining::numeric * l.price), 0)
    FROM ngen_market_v1.inventory i JOIN ngen_market_v1.listing l ON i.actor = l.maker
    WHERE i.account = p_account AND l.side = 'buy' AND l.state = 'open';
$$;

-- Existing GameCredit writers take the same account row locks. An ordinary
-- transfer must not spend a buy listing's reserved credits.
CREATE FUNCTION ngen_market_v1.guard_reservation() RETURNS trigger
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF NEW.balance < OLD.balance AND NEW.balance < ngen_market_v1.reserved_cash(NEW.id) THEN
        RAISE EXCEPTION 'credits reserved by a buy listing' USING ERRCODE = 'NG001';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER guard_market_reservation AFTER UPDATE OF balance ON ngen_ledger_v1.account
    FOR EACH ROW EXECUTE FUNCTION ngen_market_v1.guard_reservation();

-- Trusted authority supplies the actor after checking station admission. Do
-- not issue a client receipt until the command's transaction has committed.
CREATE FUNCTION ngen_market_v1.apply(
    p_operation bigint, p_actor bigint, p_action text, p_side text, p_listing bigint,
    p_quantity bigint, p_price bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    canonical jsonb;
    stored ngen_market_v1.history%ROWTYPE;
    participant ngen_market_v1.inventory%ROWTYPE;
    maker_inventory ngen_market_v1.inventory%ROWTYPE;
    stock_from ngen_market_v1.inventory%ROWTYPE;
    stock_to ngen_market_v1.inventory%ROWTYPE;
    current_listing ngen_market_v1.listing%ROWTYPE;
    debit ngen_ledger_v1.account%ROWTYPE;
    credit ngen_ledger_v1.account%ROWTYPE;
    position bigint;
    balance bigint;
    held_stock numeric;
    units bigint := p_quantity;
    total bigint := 0;
    result jsonb;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_actor IS NULL OR p_actor <= 0 OR NOT coalesce(
        CASE
        WHEN p_action IN ('deposit', 'withdraw') THEN
            p_side IS NULL AND p_listing IS NULL AND p_price IS NULL AND p_quantity > 0
        WHEN p_side IN ('buy', 'sell') AND p_listing > 0 THEN
            CASE p_action
            WHEN 'post' THEN p_quantity > 0 AND p_price > 0
            WHEN 'fill' THEN p_quantity > 0 AND p_price IS NULL
            WHEN 'cancel' THEN p_quantity IS NULL AND p_price IS NULL
            ELSE false
            END
        ELSE false
        END, false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    canonical := jsonb_build_object('actor', p_actor, 'action', p_action, 'side', p_side,
                                   'listing', p_listing, 'quantity', p_quantity, 'price', p_price);
    SELECT cursor INTO STRICT position FROM ngen_market_v1.head WHERE singleton FOR UPDATE;
    SELECT * INTO stored FROM ngen_market_v1.history WHERE operation_id = p_operation;
    IF FOUND THEN
        IF stored.request->'actor' IS DISTINCT FROM to_jsonb(p_actor) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF stored.request IS DISTINCT FROM canonical THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        RETURN stored.receipt;
    END IF;
    SELECT i.* INTO participant FROM ngen_market_v1.inventory i
        JOIN ngen_ledger_v1.account a ON a.id = i.account AND a.owner_id = i.actor WHERE i.actor = p_actor;
    IF NOT FOUND THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    SELECT * INTO current_listing FROM ngen_market_v1.listing WHERE side = p_side AND listing = p_listing;
    IF p_action = 'post' THEN
        IF current_listing.listing IS NOT NULL THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        IF p_quantity::numeric * p_price > 9223372036854775807 THEN
            RETURN jsonb_build_object('status', 'overflow');
        END IF;
        IF p_side = 'sell' THEN
            IF participant.station < p_quantity THEN
                RETURN jsonb_build_object('status', 'insufficient');
            END IF;
            UPDATE ngen_market_v1.inventory SET station = station - p_quantity WHERE actor = p_actor;
        ELSE
            SELECT a.balance INTO STRICT balance FROM ngen_ledger_v1.account a
                WHERE id = participant.account FOR UPDATE;
            IF balance - ngen_market_v1.reserved_cash(participant.account) < p_quantity::numeric * p_price THEN
                RETURN jsonb_build_object('status', 'insufficient');
            END IF;
            -- Advance MVCC so stale ledger snapshots cannot debit against an older hold.
            UPDATE ngen_ledger_v1.account a SET balance = a.balance WHERE id = participant.account;
        END IF;
        INSERT INTO ngen_market_v1.listing VALUES (p_side, p_listing, p_actor, p_price, p_quantity, 'open')
            RETURNING * INTO current_listing;
    ELSIF p_action = 'cancel' THEN
        IF current_listing.maker IS DISTINCT FROM p_actor OR current_listing.state <> 'open' THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        units := current_listing.remaining;
        IF p_side = 'sell' THEN
            UPDATE ngen_market_v1.inventory SET station = station + units WHERE actor = p_actor;
        ELSE
            -- Releasing a buy hold shares the account lock with ordinary spending.
            UPDATE ngen_ledger_v1.account a SET balance = a.balance WHERE id = participant.account;
        END IF;
        UPDATE ngen_market_v1.listing SET remaining = 0, state = 'cancelled'
            WHERE side = p_side AND listing = p_listing RETURNING * INTO current_listing;
    ELSIF p_action = 'deposit' THEN
        IF participant.vessel < p_quantity THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        UPDATE ngen_market_v1.inventory SET vessel = vessel - p_quantity, station = station + p_quantity
            WHERE actor = p_actor;
    ELSIF p_action = 'withdraw' THEN
        IF participant.station < p_quantity THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        UPDATE ngen_market_v1.inventory SET station = station - p_quantity, vessel = vessel + p_quantity
            WHERE actor = p_actor;
    ELSE
        IF current_listing.maker IS NULL OR current_listing.maker = p_actor THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF current_listing.remaining < p_quantity THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        total := p_quantity * current_listing.price; -- Bounded when the listing was placed.
        SELECT * INTO STRICT maker_inventory FROM ngen_market_v1.inventory WHERE actor = current_listing.maker;
        IF p_side = 'buy' THEN
            stock_from := participant;
            stock_to := maker_inventory;
            IF stock_from.station < p_quantity THEN
                RETURN jsonb_build_object('status', 'insufficient');
            END IF;
        ELSE
            stock_from := maker_inventory;
            stock_to := participant;
        END IF;
        -- Include held sell stock in the receiving actor's total so it will
        -- always be possible to return those units on cancellation.
        SELECT coalesce(sum(remaining), 0) INTO held_stock FROM ngen_market_v1.listing
            WHERE maker = stock_to.actor AND side = 'sell' AND state = 'open';
        IF stock_to.station::numeric + stock_to.vessel + held_stock + p_quantity > 9223372036854775807 THEN
            RETURN jsonb_build_object('status', 'overflow');
        END IF;

        -- Share the transfer adapter's payment namespace and lock order. Never
        -- consume a pre-existing ledger receipt as payment for newly moved stock.
        PERFORM pg_advisory_xact_lock(-p_operation);
        IF EXISTS (SELECT 1 FROM ngen_ledger_v1.journal WHERE operation_id = p_operation) THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        PERFORM id FROM ngen_ledger_v1.account WHERE id IN (stock_to.account, stock_from.account)
            ORDER BY id FOR UPDATE;
        SELECT * INTO STRICT debit FROM ngen_ledger_v1.account WHERE id = stock_to.account;
        SELECT * INTO STRICT credit FROM ngen_ledger_v1.account WHERE id = stock_from.account;
        IF debit.owner_id <> stock_to.actor OR credit.owner_id <> stock_from.actor THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF debit.balance < total OR (p_side = 'sell' AND
           debit.balance - ngen_market_v1.reserved_cash(debit.id) < total) THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        IF credit.balance > 9223372036854775807 - total THEN
            RETURN jsonb_build_object('status', 'overflow');
        END IF;

        UPDATE ngen_market_v1.listing
            SET remaining = remaining - p_quantity,
                state = CASE WHEN remaining = p_quantity THEN 'filled' ELSE 'open' END
            WHERE side = p_side AND listing = p_listing RETURNING * INTO current_listing;
        IF p_side = 'buy' THEN
            UPDATE ngen_market_v1.inventory SET station = station - p_quantity WHERE actor = stock_from.actor;
        END IF;
        UPDATE ngen_market_v1.inventory SET station = station + p_quantity WHERE actor = stock_to.actor;
        UPDATE ngen_ledger_v1.account SET balance = debit.balance - total WHERE id = debit.id;
        UPDATE ngen_ledger_v1.account SET balance = credit.balance + total WHERE id = credit.id;
        INSERT INTO ngen_ledger_v1.journal (operation_id, actor_id, debit_id, credit_id, amount, debit_after, credit_after)
            VALUES (p_operation, debit.owner_id, debit.id, credit.id, total, debit.balance - total, credit.balance + total);
        INSERT INTO ngen_ledger_v1.outbox (operation_id) VALUES (p_operation);
    END IF;

    position := position + 1;
    UPDATE ngen_market_v1.head SET cursor = position WHERE singleton;
    result := jsonb_build_object('status', 'ok', 'cursor', position, 'side', p_side, 'listing', p_listing,
                                'units', units, 'remaining', current_listing.remaining, 'total', total);
    INSERT INTO ngen_market_v1.history VALUES (position, p_operation, canonical, result);
    RETURN result;
END;
$$;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_market_v1 FROM PUBLIC;
COMMIT;
