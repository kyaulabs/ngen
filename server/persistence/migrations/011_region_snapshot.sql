BEGIN;

-- One immutable transfer per source epoch. Only the trusted coordinator reads
-- native bytes; a simulation login may publish but never update a snapshot.
CREATE TABLE ngen_region_v1.snapshot (
    transfer bigint PRIMARY KEY CHECK (transfer > 0),
    region bigint NOT NULL REFERENCES ngen_region_v1.ownership,
    epoch bigint NOT NULL CHECK (epoch > 0),
    tick bigint NOT NULL CHECK (tick > 0),
    payload bytea NOT NULL CHECK (octet_length(payload) = 8802),
    digest bytea NOT NULL CHECK (digest = sha256(payload)),
    UNIQUE (region, epoch)
);

-- Touch both member rows in the publication transaction. Even an apply()
-- already waiting for the region must admit against the updated member row.
ALTER TABLE ngen_region_v1.member ADD COLUMN sealed_epoch bigint;
CREATE FUNCTION ngen_region_v1.check_seal() RETURNS trigger
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (SELECT 1 FROM ngen_region_v1.ownership
               WHERE region = NEW.region AND epoch = NEW.sealed_epoch) THEN
        -- Suppress admission: apply() returns stale when it updated no row.
        RETURN NULL;
    END IF;
    RETURN NEW;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.check_seal FROM PUBLIC;
CREATE TRIGGER check_seal BEFORE UPDATE OF admitted ON ngen_region_v1.member
    FOR EACH ROW WHEN (NEW.admitted IS NOT NULL AND NEW.sealed_epoch IS NOT NULL)
    EXECUTE FUNCTION ngen_region_v1.check_seal();

-- Zero-based little-endian fields in NER v1 and its embedded NEC v2. Only
-- positive signed values can match a database identity or completed tick.
CREATE FUNCTION ngen_region_v1.le64(bytes bytea, pos integer) RETURNS bigint
LANGUAGE sql IMMUTABLE STRICT SET search_path = pg_catalog, pg_temp AS $$
    SELECT bit_or(get_byte(bytes, pos + i)::bigint << (8 * i)) FROM generate_series(0, 7) i
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.le64 FROM PUBLIC;

CREATE FUNCTION ngen_region_v1.publish(
    p_region bigint, p_epoch bigint, p_transfer bigint, p_tick bigint, p_payload bytea, p_digest bytea
) RETURNS text
LANGUAGE plpgsql STRICT SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    PERFORM region FROM ngen_region_v1.ownership
        WHERE region = p_region AND writer = session_user AND epoch = p_epoch FOR UPDATE;
    IF NOT FOUND THEN
        RETURN 'stale';
    END IF;
    IF p_transfer <= 0 OR p_tick <= 0 OR octet_length(p_payload) <> 8802 OR
       octet_length(p_digest) <> 32 OR sha256(p_payload) <> p_digest THEN
        RETURN 'invalid';
    END IF;
    -- The native reader verifies executable, field, seats and solver. Bind the
    -- key and ordered record's tick here, not just a caller-supplied digest.
    IF substring(p_payload FROM 1 FOR 4) <> decode('4e455201', 'hex') OR
       ngen_region_v1.le64(p_payload, 4) <> p_region OR
       ngen_region_v1.le64(p_payload, 12) <> p_epoch OR
       ngen_region_v1.le64(p_payload, 20) <> p_transfer OR
       substring(p_payload FROM 199 FOR 4) <> decode('4e454302', 'hex') OR
       ngen_region_v1.le64(p_payload, 274) <> p_tick OR
       (SELECT array_agg(actor ORDER BY actor) FROM ngen_region_v1.member WHERE region = p_region)
       IS DISTINCT FROM (SELECT array_agg(actor ORDER BY actor) FROM
           (VALUES (ngen_region_v1.le64(p_payload, 282)),
                   (ngen_region_v1.le64(p_payload, 298))) AS seats(actor)) THEN
        RETURN 'invalid';
    END IF;
    IF current_setting('fsync') <> 'on' OR current_setting('synchronous_commit') <> 'on' OR
       current_setting('transaction_isolation') <> 'read committed' THEN
        RETURN 'unsafe';
    END IF;
    -- The region lock has drained previously admitted changes. Do not cut
    -- through a durable destruction intent still waiting for its outcome.
    IF EXISTS (SELECT 1 FROM ngen_region_v1.member m JOIN ngen_lifecycle_v1.ship s USING (actor)
               WHERE m.region = p_region AND (m.admitted IS NOT NULL OR s.state = 'pending')) THEN
        RETURN 'busy';
    END IF;
    INSERT INTO ngen_region_v1.snapshot VALUES
        (p_transfer, p_region, p_epoch, p_tick, p_payload, p_digest)
        ON CONFLICT DO NOTHING;
    IF FOUND THEN
        UPDATE ngen_region_v1.member SET sealed_epoch = p_epoch WHERE region = p_region;
    ELSIF NOT EXISTS (
        SELECT 1 FROM ngen_region_v1.snapshot WHERE transfer = p_transfer AND region = p_region
          AND epoch = p_epoch AND tick = p_tick AND digest = p_digest AND payload = p_payload
    ) THEN
        RETURN 'conflict';
    END IF;
    -- This is not an acknowledgement until synchronous COMMIT succeeds.
    RETURN 'stored';
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.publish FROM PUBLIC;
COMMIT;
