BEGIN;

-- The coordinator names the two simulation logins before quiescing the source.
CREATE TABLE ngen_region_v1.handoff (
    transfer bigint PRIMARY KEY CHECK (transfer > 0),
    region bigint NOT NULL REFERENCES ngen_region_v1.ownership,
    epoch bigint NOT NULL CHECK (epoch > 0),
    source name NOT NULL,
    destination name NOT NULL CHECK (destination <> source),
    UNIQUE (region, epoch)
);
ALTER TABLE ngen_region_v1.ownership
    ADD COLUMN transfer bigint REFERENCES ngen_region_v1.snapshot,
    ADD COLUMN acknowledgement bytea,
    ADD COLUMN paused_writer name;
-- Compare top-level transactions, even when publication used a savepoint.
ALTER TABLE ngen_region_v1.snapshot ADD COLUMN publication xid8 NOT NULL DEFAULT pg_current_xact_id();

-- Live ownership changes, including an abort back to the same source, must
-- reference the prepared snapshot. Explicit revocation may still pause writes.
CREATE FUNCTION ngen_region_v1.require_snapshot() RETURNS trigger
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    -- The schema owner installs both SECURITY DEFINER operations. Do not
    -- accept direct updates from an old coordinator with residual grants.
    IF current_user <> pg_get_userbyid((SELECT relowner FROM pg_class WHERE oid = TG_RELID)) THEN
        RAISE EXCEPTION 'registry function required' USING ERRCODE = '42501';
    END IF;
    IF current_setting('fsync') <> 'on' OR current_setting('synchronous_commit') <> 'on' OR
       current_setting('transaction_isolation') <> 'read committed' THEN
        RAISE EXCEPTION 'unsafe registry transaction' USING ERRCODE = '55000';
    END IF;
    -- A pause is not a second way to transfer a live region. Preserve the
    -- last login across revocation; only an initially idle region lacks one.
    NEW.paused_writer := NULL;
    IF NEW.transfer IS NOT DISTINCT FROM OLD.transfer AND
       NEW.acknowledgement IS NOT DISTINCT FROM OLD.acknowledgement THEN
        IF NEW.writer IS NULL THEN
            NEW.paused_writer := coalesce(OLD.writer, OLD.paused_writer);
            RETURN NEW;
        ELSIF OLD.writer IS NULL AND (OLD.paused_writer IS NULL OR OLD.paused_writer = NEW.writer) THEN
            RETURN NEW;
        END IF;
    END IF;
    IF NOT EXISTS (
        SELECT 1 FROM ngen_region_v1.handoff h JOIN ngen_region_v1.snapshot s
            USING (transfer, region, epoch)
        WHERE h.transfer = NEW.transfer AND h.region = OLD.region AND h.epoch = OLD.epoch
          AND h.source = OLD.writer AND NEW.writer IN (h.source, h.destination)
          AND s.digest = NEW.acknowledgement AND s.publication <> pg_current_xact_id()
    ) THEN
        RAISE EXCEPTION 'committed snapshot required' USING ERRCODE = '55000';
    END IF;
    RETURN NEW;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.require_snapshot FROM PUBLIC;
CREATE TRIGGER require_snapshot BEFORE UPDATE ON ngen_region_v1.ownership
    FOR EACH ROW EXECUTE FUNCTION ngen_region_v1.require_snapshot();

-- Separate administrative operation. NULL pauses; a login resumes only the
-- paused writer (or starts a never-assigned region) at a new epoch.
CREATE FUNCTION ngen_region_v1.set_writer(p_region bigint, p_epoch bigint, p_writer name)
RETURNS boolean LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    UPDATE ngen_region_v1.ownership SET writer = p_writer, epoch = epoch + 1
        WHERE region = p_region AND epoch = p_epoch AND epoch < 9223372036854775807
          AND ((writer IS NOT NULL AND p_writer IS NULL) OR
               (writer IS NULL AND p_writer IS NOT NULL AND (paused_writer IS NULL OR paused_writer = p_writer)));
    RETURN FOUND;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.set_writer FROM PUBLIC;

-- Grant only to the trusted coordinator. A false decision resumes the source
-- with a fresh epoch; never unseal the epoch that published the snapshot.
CREATE FUNCTION ngen_region_v1.decide(
    p_region bigint, p_epoch bigint, p_transfer bigint, p_tick bigint, p_digest bytea, p_move boolean
) RETURNS text
LANGUAGE plpgsql STRICT SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    owner ngen_region_v1.ownership%ROWTYPE;
    plan ngen_region_v1.handoff%ROWTYPE;
    chosen name;
BEGIN
    IF current_setting('fsync') <> 'on' OR current_setting('synchronous_commit') <> 'on' OR
       current_setting('transaction_isolation') <> 'read committed' THEN
        RETURN 'unsafe';
    END IF;
    SELECT * INTO owner FROM ngen_region_v1.ownership WHERE region = p_region FOR UPDATE;
    IF NOT FOUND OR p_epoch = 9223372036854775807 THEN
        RETURN 'stale';
    END IF;
    SELECT h.* INTO plan FROM ngen_region_v1.handoff h JOIN ngen_region_v1.snapshot s
        USING (transfer, region, epoch)
        WHERE h.region = p_region AND h.epoch = p_epoch AND h.transfer = p_transfer
          AND s.tick = p_tick AND s.digest = p_digest AND s.publication <> pg_current_xact_id();
    IF NOT FOUND THEN
        RETURN 'stale';
    END IF;
    chosen := CASE WHEN p_move THEN plan.destination ELSE plan.source END;
    IF owner.epoch = p_epoch AND owner.writer = plan.source THEN
        UPDATE ngen_region_v1.ownership SET epoch = p_epoch + 1, writer = chosen,
            transfer = p_transfer, acknowledgement = p_digest WHERE region = p_region;
    ELSIF owner.epoch <> p_epoch + 1 OR owner.writer IS DISTINCT FROM chosen OR
          owner.transfer IS DISTINCT FROM p_transfer OR owner.acknowledgement IS DISTINCT FROM p_digest THEN
        RETURN 'stale';
    END IF;
    RETURN CASE WHEN p_move THEN 'destination' ELSE 'source' END;
END;
$$;
REVOKE EXECUTE ON FUNCTION ngen_region_v1.decide FROM PUBLIC;
COMMIT;
