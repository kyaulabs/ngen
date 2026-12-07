BEGIN;

CREATE TABLE ngen_ledger_v1.recovery_clock (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    stream uuid NOT NULL DEFAULT pg_catalog.gen_random_uuid(),
    cursor bigint NOT NULL DEFAULT 0 CHECK (cursor >= 0)
);
INSERT INTO ngen_ledger_v1.recovery_clock DEFAULT VALUES;

CREATE TABLE ngen_ledger_v1.recovery_event (
    cursor bigint PRIMARY KEY CHECK (cursor > 0),
    kind text NOT NULL CHECK (kind IN ('transfer', 'deliver', 'ack')),
    operation_id bigint NOT NULL REFERENCES ngen_ledger_v1.journal,
    UNIQUE (kind, operation_id)
);

-- The private clock row is written transactionally and held until commit.
-- Unlike an operation ID, timestamp, or sequence, its cursor follows commit order.
-- The worker may mutate ledger facts but cannot write the recovery clock directly.
CREATE FUNCTION ngen_ledger_v1.record_recovery_event() RETURNS trigger
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    position bigint;
BEGIN
    UPDATE ngen_ledger_v1.recovery_clock SET cursor = cursor + 1 WHERE singleton
        RETURNING cursor INTO STRICT position;
    INSERT INTO ngen_ledger_v1.recovery_event (cursor, kind, operation_id)
        VALUES (position, TG_ARGV[0], NEW.operation_id);
    RETURN NEW;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_ledger_v1.record_recovery_event() FROM PUBLIC;

CREATE TRIGGER capture_transfer AFTER INSERT ON ngen_ledger_v1.outbox
    FOR EACH ROW EXECUTE FUNCTION ngen_ledger_v1.record_recovery_event('transfer');
CREATE TRIGGER capture_delivery AFTER INSERT ON ngen_ledger_v1.inbox
    FOR EACH ROW EXECUTE FUNCTION ngen_ledger_v1.record_recovery_event('deliver');
CREATE TRIGGER capture_ack AFTER UPDATE OF delivered ON ngen_ledger_v1.outbox
    FOR EACH ROW WHEN (NEW.delivered AND NOT OLD.delivered)
    EXECUTE FUNCTION ngen_ledger_v1.record_recovery_event('ack');

-- A single transient vessel position in this fixture. Preserve its saved
-- tick rather than advancing it when durable ledger events are replayed.
CREATE TABLE ngen_ledger_v1.recovery_pose (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    tick bigint NOT NULL CHECK (tick >= 0),
    vessel_id bigint NOT NULL CHECK (vessel_id > 0),
    x_mm bigint NOT NULL CHECK (x_mm BETWEEN -1000000000 AND 1000000000),
    y_mm bigint NOT NULL CHECK (y_mm BETWEEN -1000000000 AND 1000000000),
    z_mm bigint NOT NULL CHECK (z_mm BETWEEN -1000000000 AND 1000000000)
);

CREATE FUNCTION ngen_ledger_v1.capture_checkpoint(
    p_tick bigint, p_vessel bigint, p_x bigint, p_y bigint, p_z bigint
) RETURNS jsonb
LANGUAGE plpgsql STABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    snapshot jsonb;
BEGIN
    IF p_tick < 0 OR p_vessel <= 0 OR
       p_x NOT BETWEEN -1000000000 AND 1000000000 OR
       p_y NOT BETWEEN -1000000000 AND 1000000000 OR
       p_z NOT BETWEEN -1000000000 AND 1000000000 THEN
        RAISE EXCEPTION 'invalid checkpoint pose' USING ERRCODE = '22023';
    END IF;
    -- STABLE functions share the calling statement's snapshot for all reads.
    SELECT jsonb_build_object(
        'format', 'ngen-checkpoint-1', 'stream', stream, 'cursor', cursor,
        'pose', jsonb_build_object('tick', p_tick, 'vessel_id', p_vessel,
                                  'x_mm', p_x, 'y_mm', p_y, 'z_mm', p_z),
        'accounts', (SELECT coalesce(jsonb_agg(a ORDER BY id), '[]')
                     FROM (SELECT * FROM ngen_ledger_v1.account ORDER BY id LIMIT 4097) a),
        'journal', (SELECT coalesce(jsonb_agg(j ORDER BY operation_id), '[]')
                    FROM (SELECT * FROM ngen_ledger_v1.journal ORDER BY operation_id LIMIT 4097) j),
        'outbox', (SELECT coalesce(jsonb_agg(o ORDER BY operation_id), '[]')
                   FROM (SELECT * FROM ngen_ledger_v1.outbox ORDER BY operation_id LIMIT 4097) o),
        'inbox', (SELECT coalesce(jsonb_agg(i ORDER BY operation_id), '[]')
                  FROM (SELECT * FROM ngen_ledger_v1.inbox ORDER BY operation_id LIMIT 4097) i)
    ) INTO STRICT snapshot FROM ngen_ledger_v1.recovery_clock WHERE singleton;
    IF jsonb_array_length(snapshot->'accounts') > 4096 OR
       jsonb_array_length(snapshot->'journal') > 4096 OR
       jsonb_array_length(snapshot->'outbox') > 4096 OR
       jsonb_array_length(snapshot->'inbox') > 4096 THEN
        RAISE EXCEPTION 'checkpoint exceeds record budget' USING ERRCODE = '54000';
    END IF;
    RETURN snapshot;
END;
$$;

CREATE FUNCTION ngen_ledger_v1.capture_tail(checkpoint jsonb) RETURNS jsonb
LANGUAGE plpgsql STABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    head ngen_ledger_v1.recovery_clock%ROWTYPE;
    start_at bigint := (checkpoint->>'cursor')::bigint;
    suffix jsonb;
BEGIN
    SELECT * INTO STRICT head FROM ngen_ledger_v1.recovery_clock WHERE singleton;
    IF checkpoint->>'format' IS DISTINCT FROM 'ngen-checkpoint-1' OR
       (checkpoint->>'stream')::uuid IS DISTINCT FROM head.stream OR
       start_at IS NULL OR start_at < 0 OR start_at > head.cursor THEN
        RAISE EXCEPTION 'checkpoint is not on this journal stream' USING ERRCODE = '22023';
    END IF;
    IF head.cursor - start_at > 4096 THEN
        RAISE EXCEPTION 'tail exceeds record budget' USING ERRCODE = '54000';
    END IF;
    SELECT coalesce(jsonb_agg(jsonb_build_object(
        'cursor', e.cursor, 'kind', e.kind, 'operation_id', e.operation_id,
        'transfer', CASE WHEN e.kind = 'transfer' THEN to_jsonb(j) END) ORDER BY e.cursor), '[]')
    INTO suffix
    FROM ngen_ledger_v1.recovery_event e
    JOIN ngen_ledger_v1.journal j USING (operation_id)
    WHERE e.cursor > start_at AND e.cursor <= head.cursor;
    IF jsonb_array_length(suffix) <> head.cursor - start_at THEN
        RAISE EXCEPTION 'journal tail is incomplete' USING ERRCODE = '22023';
    END IF;
    RETURN jsonb_build_object('format', 'ngen-tail-1', 'stream', head.stream,
                             'after', start_at, 'through', head.cursor, 'events', suffix);
END;
$$;

-- Reconstruct only in an empty, isolated staging database. The owner invokes
-- this transaction; application worker grants do not include this function.
CREATE FUNCTION ngen_ledger_v1.restore_checkpoint(checkpoint jsonb, tail jsonb) RETURNS bigint
LANGUAGE plpgsql STRICT SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    waypoint bigint := (checkpoint->>'cursor')::bigint;
    destination bigint := (tail->>'through')::bigint;
    lineage uuid := (checkpoint->>'stream')::uuid;
    event jsonb;
    operation bigint;
    posting ngen_ledger_v1.journal%ROWTYPE;
    debit_account ngen_ledger_v1.account%ROWTYPE;
    credit_account ngen_ledger_v1.account%ROWTYPE;
BEGIN
    IF checkpoint->>'format' IS DISTINCT FROM 'ngen-checkpoint-1' OR
       tail->>'format' IS DISTINCT FROM 'ngen-tail-1' OR lineage IS NULL OR
       (tail->>'stream')::uuid IS DISTINCT FROM lineage OR waypoint IS NULL OR waypoint < 0 OR
       (tail->>'after')::bigint IS DISTINCT FROM waypoint OR
       destination IS NULL OR destination < waypoint OR destination - waypoint > 4096 OR
       jsonb_typeof(tail->'events') IS DISTINCT FROM 'array' OR
       jsonb_array_length(tail->'events') <> destination - waypoint THEN
        RAISE EXCEPTION 'checkpoint and tail do not match' USING ERRCODE = '22023';
    END IF;
    IF jsonb_typeof(checkpoint->'pose') IS DISTINCT FROM 'object' OR
       EXISTS (SELECT 1 FROM unnest(ARRAY['accounts','journal','outbox','inbox']) AS field
               WHERE jsonb_typeof(checkpoint->field) IS DISTINCT FROM 'array') OR
       jsonb_array_length(checkpoint->'accounts') > 4096 OR
       jsonb_array_length(checkpoint->'journal') > 4096 OR
       jsonb_array_length(checkpoint->'outbox') > 4096 OR
       jsonb_array_length(checkpoint->'inbox') > 4096 THEN
        RAISE EXCEPTION 'checkpoint records are invalid' USING ERRCODE = '22023';
    END IF;

    LOCK TABLE ngen_ledger_v1.account, ngen_ledger_v1.journal, ngen_ledger_v1.outbox,
               ngen_ledger_v1.inbox, ngen_ledger_v1.recovery_clock,
               ngen_ledger_v1.recovery_event, ngen_ledger_v1.recovery_pose IN ACCESS EXCLUSIVE MODE;
    IF EXISTS (SELECT 1 FROM ngen_ledger_v1.account) OR
       EXISTS (SELECT 1 FROM ngen_ledger_v1.recovery_pose) OR
       NOT EXISTS (SELECT 1 FROM ngen_ledger_v1.recovery_clock WHERE cursor = 0) THEN
        RAISE EXCEPTION 'restore requires an empty staging ledger' USING ERRCODE = '55000';
    END IF;
    -- Do not emit a new live tail for imported history. Leave foreign keys and
    -- constraints active; rollback restores both all data and trigger states.
    ALTER TABLE ngen_ledger_v1.outbox DISABLE TRIGGER capture_transfer;
    ALTER TABLE ngen_ledger_v1.outbox DISABLE TRIGGER capture_ack;
    ALTER TABLE ngen_ledger_v1.inbox DISABLE TRIGGER capture_delivery;

    INSERT INTO ngen_ledger_v1.account
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_ledger_v1.account, checkpoint->'accounts');
    INSERT INTO ngen_ledger_v1.journal
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_ledger_v1.journal, checkpoint->'journal');
    INSERT INTO ngen_ledger_v1.outbox
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_ledger_v1.outbox, checkpoint->'outbox');
    INSERT INTO ngen_ledger_v1.inbox
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_ledger_v1.inbox, checkpoint->'inbox');
    INSERT INTO ngen_ledger_v1.recovery_pose (tick, vessel_id, x_mm, y_mm, z_mm)
        SELECT tick, vessel_id, x_mm, y_mm, z_mm
        FROM jsonb_populate_record(NULL::ngen_ledger_v1.recovery_pose, checkpoint->'pose');

    IF EXISTS (SELECT 1 FROM ngen_ledger_v1.journal j
               LEFT JOIN ngen_ledger_v1.outbox o USING (operation_id)
               LEFT JOIN ngen_ledger_v1.inbox i USING (operation_id)
               WHERE o.operation_id IS NULL OR (o.delivered AND i.operation_id IS NULL) OR
                   (i.operation_id IS NOT NULL AND (i.account_id <> j.credit_id OR i.amount <> j.amount))) THEN
        RAISE EXCEPTION 'checkpoint has invalid delivery state' USING ERRCODE = '22023';
    END IF;

    FOR event IN SELECT value FROM jsonb_array_elements(tail->'events') LOOP
        waypoint := waypoint + 1;
        operation := (event->>'operation_id')::bigint;
        IF (event->>'cursor')::bigint IS DISTINCT FROM waypoint OR operation IS NULL OR operation <= 0 THEN
            RAISE EXCEPTION 'tail gaps or invalid operation' USING ERRCODE = '22023';
        END IF;
        CASE event->>'kind'
        WHEN 'transfer' THEN
            posting := jsonb_populate_record(NULL::ngen_ledger_v1.journal, event->'transfer');
            SELECT * INTO STRICT debit_account FROM ngen_ledger_v1.account WHERE id = posting.debit_id;
            SELECT * INTO STRICT credit_account FROM ngen_ledger_v1.account WHERE id = posting.credit_id;
            IF posting.operation_id IS DISTINCT FROM operation OR
               posting.actor_id IS DISTINCT FROM debit_account.owner_id OR
               posting.amount IS NULL OR posting.amount <= 0 OR
               posting.amount > debit_account.balance OR
               posting.debit_after IS DISTINCT FROM debit_account.balance::numeric - posting.amount OR
               posting.credit_after IS DISTINCT FROM credit_account.balance::numeric + posting.amount THEN
                RAISE EXCEPTION 'tail receipt does not match transfer' USING ERRCODE = '22023';
            END IF;
            INSERT INTO ngen_ledger_v1.journal SELECT posting.*;
            UPDATE ngen_ledger_v1.account SET balance = posting.debit_after WHERE id = posting.debit_id;
            UPDATE ngen_ledger_v1.account SET balance = posting.credit_after WHERE id = posting.credit_id;
            INSERT INTO ngen_ledger_v1.outbox (operation_id) VALUES (operation);
        WHEN 'deliver' THEN
            SELECT * INTO STRICT posting FROM ngen_ledger_v1.journal WHERE operation_id = operation;
            INSERT INTO ngen_ledger_v1.inbox VALUES (operation, posting.credit_id, posting.amount);
        WHEN 'ack' THEN
            UPDATE ngen_ledger_v1.outbox SET delivered = true WHERE operation_id = operation AND NOT delivered
                AND EXISTS (SELECT 1 FROM ngen_ledger_v1.inbox WHERE operation_id = operation);
            IF NOT FOUND THEN
                RAISE EXCEPTION 'tail acknowledges an undelivered operation' USING ERRCODE = '22023';
            END IF;
        ELSE
            RAISE EXCEPTION 'unknown tail event' USING ERRCODE = '22023';
        END CASE;
    END LOOP;
    ALTER TABLE ngen_ledger_v1.outbox ENABLE TRIGGER capture_transfer;
    ALTER TABLE ngen_ledger_v1.outbox ENABLE TRIGGER capture_ack;
    ALTER TABLE ngen_ledger_v1.inbox ENABLE TRIGGER capture_delivery;
    RETURN destination;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_ledger_v1.capture_checkpoint(bigint, bigint, bigint, bigint, bigint),
    ngen_ledger_v1.capture_tail(jsonb), ngen_ledger_v1.restore_checkpoint(jsonb, jsonb) FROM PUBLIC;
COMMIT;
