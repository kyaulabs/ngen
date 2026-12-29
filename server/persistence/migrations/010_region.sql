BEGIN;
CREATE SCHEMA ngen_region_v1;

-- One trusted login per simulation process. Provision the fixed roster offline.
CREATE TABLE ngen_region_v1.ownership (
    region bigint PRIMARY KEY CHECK (region > 0),
    writer name,
    epoch bigint NOT NULL DEFAULT 1 CHECK (epoch > 0)
);
CREATE TABLE ngen_region_v1.member (
    actor bigint PRIMARY KEY REFERENCES ngen_lifecycle_v1.ship,
    region bigint NOT NULL REFERENCES ngen_region_v1.ownership,
    -- Only the nested command sees this value. Never commit an open admission.
    admitted bigint
);

-- Only the coordinator can change ownership. A NULL writer means paused.
-- Revocation and reassignment both consume an epoch, even on the same login.
CREATE FUNCTION ngen_region_v1.advance() RETURNS trigger
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF NEW.region <> OLD.region OR NEW.epoch IS DISTINCT FROM OLD.epoch + 1 THEN
        RAISE EXCEPTION 'region epoch must advance' USING ERRCODE = '55000';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER advance_epoch BEFORE UPDATE ON ngen_region_v1.ownership
    FOR EACH ROW EXECUTE FUNCTION ngen_region_v1.advance();

-- Both workers append a receipt in the transaction that moves stock. A legacy
-- grant must not let a command commit for an enrolled pilot without a fence.
CREATE FUNCTION ngen_region_v1.guard() RETURNS trigger
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (SELECT 1 FROM ngen_region_v1.member WHERE actor = (NEW.request->>'actor')::bigint
               AND admitted IS DISTINCT FROM NEW.operation_id) THEN
        RAISE EXCEPTION 'region authority required' USING ERRCODE = 'NG002';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER region_guard BEFORE INSERT ON ngen_lifecycle_v1.history
    FOR EACH ROW EXECUTE FUNCTION ngen_region_v1.guard();
CREATE TRIGGER region_guard BEFORE INSERT ON ngen_market_v1.history
    FOR EACH ROW WHEN (NEW.request->>'action' IN ('deposit', 'withdraw'))
    EXECUTE FUNCTION ngen_region_v1.guard();

CREATE FUNCTION ngen_region_v1.apply(
    p_region bigint, p_epoch bigint, p_operation bigint, p_actor bigint,
    p_action text, p_generation bigint, p_argument bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    result jsonb;
BEGIN
    -- Lock the region before the member and the market head. FOR KEY SHARE
    -- would not conflict with an update to the non-key writer and epoch.
    UPDATE ngen_region_v1.member m SET admitted = p_operation
        FROM (SELECT region FROM ngen_region_v1.ownership
              WHERE region = p_region AND writer = session_user AND epoch = p_epoch
              FOR SHARE) o
        WHERE m.region = o.region AND m.actor = p_actor;
    IF NOT FOUND THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;
    -- Keep vessel generations and original M7 receipts independent of epochs.
    -- Only hold movements cross the station boundary, not the global order book.
    IF p_action IN ('deposit', 'withdraw') THEN
        result := ngen_lifecycle_v1.trade(p_operation, p_actor, p_action, NULL, NULL,
                                          p_argument, NULL, p_generation);
    ELSE
        result := ngen_lifecycle_v1.apply(p_operation, p_actor, p_action, p_generation, p_argument);
    END IF;
    UPDATE ngen_region_v1.member SET admitted = NULL WHERE actor = p_actor;
    RETURN result;
END;
$$;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_region_v1 FROM PUBLIC;
COMMIT;
