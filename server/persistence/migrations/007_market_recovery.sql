BEGIN;

-- This format restores the market/ledger fixture, not factory or faction
-- state. Industry changes station stock without an entry in market history.
CREATE FUNCTION ngen_market_v1.require_recovery_scope() RETURNS void
LANGUAGE plpgsql STABLE SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (SELECT 1 FROM ngen_industry_v1.job) THEN
        RAISE EXCEPTION 'portable market recovery excludes manufacturing' USING ERRCODE = '55000';
    END IF;
END;
$$;

CREATE FUNCTION ngen_market_v1.recovery_fingerprint(document jsonb) RETURNS text
LANGUAGE sql IMMUTABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
    SELECT encode(sha256(convert_to(document::text, 'UTF8')), 'hex');
$$;

CREATE FUNCTION ngen_market_v1.recovery_projection() RETURNS jsonb
LANGUAGE plpgsql STABLE SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    snapshot jsonb;
BEGIN
    SELECT jsonb_build_object('cursor', h.cursor,
        'inventory', (SELECT coalesce(jsonb_agg(i ORDER BY actor), '[]')
                      FROM (SELECT * FROM ngen_market_v1.inventory ORDER BY actor LIMIT 4097) i),
        'listing', (SELECT coalesce(jsonb_agg(l ORDER BY side, listing), '[]')
                    FROM (SELECT * FROM ngen_market_v1.listing ORDER BY side, listing LIMIT 4097) l),
        'history', (SELECT coalesce(jsonb_agg(c ORDER BY cursor), '[]')
                    FROM (SELECT * FROM ngen_market_v1.history ORDER BY cursor LIMIT 4097) c))
    INTO STRICT snapshot FROM ngen_market_v1.head h WHERE singleton;
    IF EXISTS (SELECT 1 FROM unnest(ARRAY['inventory','listing','history']) AS field
               WHERE jsonb_array_length(snapshot->field) > 4096) THEN
        RAISE EXCEPTION 'market recovery exceeds record budget' USING ERRCODE = '54000';
    END IF;
    RETURN snapshot;
END;
$$;

CREATE FUNCTION ngen_market_v1.recovery_stock() RETURNS numeric
LANGUAGE sql STABLE SET search_path = pg_catalog, pg_temp AS $$
    SELECT coalesce((SELECT sum(station::numeric + vessel) FROM ngen_market_v1.inventory), 0) +
           coalesce((SELECT sum(remaining) FROM ngen_market_v1.listing WHERE side = 'sell'), 0);
$$;

-- A stable statement cut covers both schemas, including in a transaction
-- concurrently preparing a market fill. Bind its market audit prefix as well
-- as the ledger stream and transient pose.
CREATE FUNCTION ngen_market_v1.capture_checkpoint(p_tick bigint, p_vessel bigint, p_x bigint, p_y bigint, p_z bigint)
RETURNS jsonb LANGUAGE plpgsql STABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    market jsonb;
BEGIN
    PERFORM ngen_market_v1.require_recovery_scope();
    market := ngen_market_v1.recovery_projection();
    RETURN jsonb_build_object('format', 'ngen-market-checkpoint-1',
        'ledger', ngen_ledger_v1.capture_checkpoint(p_tick, p_vessel, p_x, p_y, p_z),
        'market_cursor', market->'cursor', 'audit', ngen_market_v1.recovery_fingerprint(market->'history'),
        'stock', ngen_market_v1.recovery_stock());
END;
$$;

CREATE FUNCTION ngen_market_v1.capture_tail(checkpoint jsonb) RETURNS jsonb
LANGUAGE plpgsql STABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    market jsonb;
    ledger jsonb;
    start_at bigint := (checkpoint->>'market_cursor')::bigint;
    prefix jsonb;
BEGIN
    PERFORM ngen_market_v1.require_recovery_scope();
    market := ngen_market_v1.recovery_projection();
    IF checkpoint->>'format' IS DISTINCT FROM 'ngen-market-checkpoint-1' OR
       jsonb_typeof(checkpoint->'ledger') IS DISTINCT FROM 'object' OR
       start_at IS NULL OR start_at < 0 OR start_at > (market->>'cursor')::bigint OR
       checkpoint->'stock' IS DISTINCT FROM to_jsonb(ngen_market_v1.recovery_stock()) THEN
        RAISE EXCEPTION 'market checkpoint does not match this source' USING ERRCODE = '22023';
    END IF;
    SELECT coalesce(jsonb_agg(value ORDER BY ordinal), '[]') INTO prefix
        FROM jsonb_array_elements(market->'history') WITH ORDINALITY AS entry(value, ordinal)
        WHERE ordinal <= start_at;
    IF checkpoint->>'audit' IS DISTINCT FROM ngen_market_v1.recovery_fingerprint(prefix) THEN
        RAISE EXCEPTION 'market checkpoint audit prefix does not match this source' USING ERRCODE = '22023';
    END IF;
    -- Replay the ledger suffix; supply the market projection at that same end
    -- cut rather than submitting fills again as new ledger transactions.
    ledger := ngen_ledger_v1.capture_tail(checkpoint->'ledger');
    RETURN jsonb_build_object('format', 'ngen-market-tail-1',
        'base', ngen_market_v1.recovery_fingerprint(checkpoint), 'ledger', ledger,
        'market_at_ledger_cursor', ledger->'through', 'market', market);
END;
$$;

-- Derive listing remainders and payment amounts from the canonical requests.
-- Validate the original receipts without reapplying any business effects.
CREATE FUNCTION ngen_market_v1.check_recovery_receipts(through bigint) RETURNS void
LANGUAGE plpgsql STABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (
        WITH commands AS (
            SELECT h.*, r.*,
                row_number() OVER running AS ordinal,
                row_number() OVER (PARTITION BY r.side, r.listing ORDER BY h.cursor DESC) AS latest,
                count(*) FILTER (WHERE r.action = 'post') OVER running AS posts,
                count(*) FILTER (WHERE r.action = 'cancel') OVER running AS cancellations,
                sum(CASE r.action WHEN 'post' THEN r.quantity::numeric
                                  WHEN 'fill' THEN -r.quantity::numeric ELSE 0 END) OVER running AS remaining
            FROM ngen_market_v1.history h
            CROSS JOIN LATERAL jsonb_to_record(h.request) AS r(
                actor bigint, action text, side text, listing bigint, quantity bigint, price bigint)
            WINDOW running AS (PARTITION BY r.side, r.listing ORDER BY h.cursor ROWS UNBOUNDED PRECEDING)
        )
        SELECT 1 FROM commands c
        LEFT JOIN ngen_market_v1.inventory taker ON taker.actor = c.actor
        LEFT JOIN ngen_market_v1.listing l ON l.side = c.side AND l.listing = c.listing
        LEFT JOIN ngen_market_v1.inventory maker ON maker.actor = l.maker
        LEFT JOIN ngen_ledger_v1.journal j ON j.operation_id = c.operation_id
        WHERE c.cursor > through OR taker.actor IS NULL OR
            c.request IS DISTINCT FROM jsonb_build_object('actor', c.actor, 'action', c.action,
                'side', c.side, 'listing', c.listing, 'quantity', c.quantity, 'price', c.price) OR
            c.receipt IS DISTINCT FROM jsonb_build_object('status', 'ok', 'cursor', c.cursor,
                'side', c.side, 'listing', c.listing,
                'units', CASE WHEN c.action = 'cancel' THEN c.remaining ELSE c.quantity END,
                'remaining', CASE WHEN c.action IN ('post', 'fill') THEN c.remaining
                                  WHEN c.action = 'cancel' THEN 0 END,
                'total', CASE WHEN c.action = 'fill' THEN l.price::numeric * c.quantity ELSE 0 END) OR
            NOT coalesce(CASE
                WHEN c.action = 'post' THEN c.ordinal = 1 AND l.maker = c.actor AND
                    l.price = c.price AND c.quantity > 0
                WHEN c.action = 'fill' THEN c.posts = 1 AND c.cancellations = 0 AND c.remaining >= 0 AND
                    c.quantity > 0 AND c.price IS NULL AND maker.actor <> taker.actor AND
                    (j.actor_id, j.debit_id, j.credit_id, j.amount::numeric) =
                    (CASE l.side WHEN 'buy' THEN maker.actor ELSE taker.actor END,
                     CASE l.side WHEN 'buy' THEN maker.account ELSE taker.account END,
                     CASE l.side WHEN 'buy' THEN taker.account ELSE maker.account END,
                     l.price::numeric * c.quantity)
                WHEN c.action = 'cancel' THEN c.posts = 1 AND c.cancellations = 1 AND c.remaining > 0 AND
                    l.maker = c.actor AND c.quantity IS NULL AND c.price IS NULL
                WHEN c.action IN ('deposit', 'withdraw') THEN c.side IS NULL AND c.listing IS NULL AND
                    c.quantity > 0 AND c.price IS NULL
            END, false)
        UNION ALL
        SELECT 1 FROM ngen_market_v1.listing l LEFT JOIN commands c
            ON l.side = c.side AND l.listing = c.listing AND c.latest = 1
        WHERE c.operation_id IS NULL OR
            l.remaining IS DISTINCT FROM CASE WHEN c.action = 'cancel' THEN 0 ELSE c.remaining END OR
            l.state IS DISTINCT FROM CASE WHEN c.action = 'cancel' THEN 'cancelled'
                                          WHEN c.remaining = 0 THEN 'filled' ELSE 'open' END
    ) THEN
        RAISE EXCEPTION 'invalid market receipt, listing remainder or payment posting' USING ERRCODE = '22023';
    END IF;
END;
$$;

CREATE FUNCTION ngen_market_v1.restore_checkpoint(checkpoint jsonb, tail jsonb) RETURNS bigint
LANGUAGE plpgsql STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    market jsonb := tail->'market';
    through bigint := (market->>'cursor')::bigint;
    start_at bigint := (checkpoint->>'market_cursor')::bigint;
    cut bigint;
    prefix jsonb;
BEGIN
    IF checkpoint->>'format' IS DISTINCT FROM 'ngen-market-checkpoint-1' OR
       tail->>'format' IS DISTINCT FROM 'ngen-market-tail-1' OR
       tail->>'base' IS DISTINCT FROM ngen_market_v1.recovery_fingerprint(checkpoint) OR
       jsonb_typeof(checkpoint->'ledger') IS DISTINCT FROM 'object' OR
       jsonb_typeof(tail->'ledger') IS DISTINCT FROM 'object' OR
       jsonb_typeof(tail->'market_at_ledger_cursor') IS DISTINCT FROM 'number' OR
       tail->'market_at_ledger_cursor' IS DISTINCT FROM tail->'ledger'->'through' OR
       coalesce(start_at, -1) < 0 OR through IS NULL OR through NOT BETWEEN start_at AND 4096 OR
       EXISTS (SELECT 1 FROM unnest(ARRAY['inventory','listing','history']) AS field
               WHERE jsonb_typeof(market->field) IS DISTINCT FROM 'array') THEN
        RAISE EXCEPTION 'market checkpoint and tail do not match' USING ERRCODE = '22023';
    END IF;
    IF jsonb_array_length(market->'inventory') > 4096 OR jsonb_array_length(market->'listing') > 4096 OR
       jsonb_array_length(market->'history') <> through THEN
        RAISE EXCEPTION 'market recovery exceeds record budget or has history gaps' USING ERRCODE = '54000';
    END IF;
    SELECT coalesce(jsonb_agg(value ORDER BY ordinal), '[]') INTO prefix
        FROM jsonb_array_elements(market->'history') WITH ORDINALITY AS entry(value, ordinal)
        WHERE ordinal <= start_at;
    IF checkpoint->>'audit' IS DISTINCT FROM ngen_market_v1.recovery_fingerprint(prefix) THEN
        RAISE EXCEPTION 'market audit prefix does not match checkpoint' USING ERRCODE = '22023';
    END IF;

    LOCK TABLE ngen_market_v1.head, ngen_market_v1.inventory, ngen_market_v1.listing,
               ngen_market_v1.history IN ACCESS EXCLUSIVE MODE;
    IF NOT EXISTS (SELECT 1 FROM ngen_market_v1.head WHERE singleton AND cursor = 0) OR
       EXISTS (SELECT 1 FROM ngen_market_v1.inventory) OR EXISTS (SELECT 1 FROM ngen_market_v1.listing) OR
       EXISTS (SELECT 1 FROM ngen_market_v1.history) THEN
        RAISE EXCEPTION 'market restore requires empty staging' USING ERRCODE = '55000';
    END IF;
    cut := ngen_ledger_v1.restore_checkpoint(checkpoint->'ledger', tail->'ledger');
    INSERT INTO ngen_market_v1.inventory
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_market_v1.inventory, market->'inventory');
    INSERT INTO ngen_market_v1.listing
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_market_v1.listing, market->'listing');
    INSERT INTO ngen_market_v1.history
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_market_v1.history, market->'history');
    UPDATE ngen_market_v1.head SET cursor = through WHERE singleton;

    IF checkpoint->'stock' IS DISTINCT FROM to_jsonb(ngen_market_v1.recovery_stock()) THEN
        RAISE EXCEPTION 'restored market violates stock conservation' USING ERRCODE = '22023';
    END IF;
    IF EXISTS (SELECT 1 FROM ngen_market_v1.inventory i JOIN ngen_ledger_v1.account a ON a.id = i.account
               WHERE a.owner_id <> i.actor) THEN
        RAISE EXCEPTION 'restored inventory has the wrong account owner' USING ERRCODE = '22023';
    END IF;
    IF EXISTS (SELECT 1 FROM ngen_market_v1.listing l JOIN ngen_market_v1.inventory i ON i.actor = l.maker
               JOIN ngen_ledger_v1.account a ON a.id = i.account WHERE l.side = 'buy' GROUP BY a.id
               HAVING sum(l.remaining::numeric * l.price) > max(a.balance)) THEN
        RAISE EXCEPTION 'restored buy holds exceed available balances' USING ERRCODE = '22023';
    END IF;
    IF EXISTS (SELECT 1 FROM ngen_market_v1.listing l JOIN ngen_market_v1.inventory i ON i.actor = l.maker
               WHERE l.side = 'sell' GROUP BY i.actor
               HAVING sum(l.remaining) + max(i.station::numeric + i.vessel) > 9223372036854775807) THEN
        RAISE EXCEPTION 'restored sell holds exceed inventory capacity' USING ERRCODE = '22023';
    END IF;
    PERFORM ngen_market_v1.check_recovery_receipts(through);
    IF market IS DISTINCT FROM ngen_market_v1.recovery_projection() THEN
        RAISE EXCEPTION 'restored market projection is not canonical' USING ERRCODE = '22023';
    END IF;
    RETURN cut;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_market_v1.require_recovery_scope(), ngen_market_v1.recovery_fingerprint(jsonb),
    ngen_market_v1.recovery_projection(), ngen_market_v1.recovery_stock(), ngen_market_v1.check_recovery_receipts(bigint),
    ngen_market_v1.capture_checkpoint(bigint, bigint, bigint, bigint, bigint), ngen_market_v1.capture_tail(jsonb),
    ngen_market_v1.restore_checkpoint(jsonb, jsonb) FROM PUBLIC;
COMMIT;
