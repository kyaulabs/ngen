BEGIN;
CREATE SCHEMA ngen_lifecycle_v1;

-- Owner enrollment binds the actor's existing vessel stock to one generation.
-- The trusted authority stops control before dispatching the loss intent.
CREATE TABLE ngen_lifecycle_v1.ship (
    actor bigint PRIMARY KEY REFERENCES ngen_market_v1.inventory,
    generation bigint NOT NULL DEFAULT 1 CHECK (generation > 0),
    state text NOT NULL DEFAULT 'live' CHECK (state IN ('live', 'pending', 'destroyed'))
);
CREATE TABLE ngen_lifecycle_v1.wreck (
    actor bigint NOT NULL REFERENCES ngen_lifecycle_v1.ship,
    generation bigint NOT NULL CHECK (generation > 0),
    units bigint NOT NULL CHECK (units >= 0),
    PRIMARY KEY (actor, generation)
);
CREATE TABLE ngen_lifecycle_v1.history (
    operation_id bigint PRIMARY KEY CHECK (operation_id > 0),
    request jsonb NOT NULL,
    receipt jsonb NOT NULL
);

-- Extend, rather than rewrite, the existing market request/receipt format.
CREATE TABLE ngen_lifecycle_v1.admission (
    operation_id bigint PRIMARY KEY CHECK (operation_id > 0),
    actor bigint NOT NULL REFERENCES ngen_lifecycle_v1.ship,
    generation bigint NOT NULL CHECK (generation > 0)
);

-- Every successful market command inserts history in the same transaction as
-- its stock and payment writes. An unversioned call must roll all of them back
-- for an enrolled pilot, including calls from previously granted market roles.
CREATE FUNCTION ngen_lifecycle_v1.guard_trade() RETURNS trigger
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (SELECT 1 FROM ngen_lifecycle_v1.ship s WHERE s.actor = (NEW.request->>'actor')::bigint
               AND (s.state <> 'live' OR NOT EXISTS (
                   SELECT 1 FROM ngen_lifecycle_v1.admission a WHERE a.operation_id = NEW.operation_id
                       AND a.actor = s.actor AND a.generation = s.generation))) THEN
        RAISE EXCEPTION 'market command requires a live vessel generation' USING ERRCODE = '55000';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER guard_trade BEFORE INSERT ON ngen_market_v1.history
    FOR EACH ROW EXECUTE FUNCTION ngen_lifecycle_v1.guard_trade();

-- The station worker still checks docking. Bind its expected generation to
-- the market operation so a delayed request cannot target a replacement ship.
CREATE FUNCTION ngen_lifecycle_v1.trade(
    p_operation bigint, p_actor bigint, p_action text, p_side text, p_listing bigint,
    p_quantity bigint, p_price bigint, p_generation bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    saved ngen_lifecycle_v1.admission%ROWTYPE;
    result jsonb;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_actor IS NULL OR p_actor <= 0 OR
       p_generation IS NULL OR p_generation <= 0 THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    PERFORM cursor FROM ngen_market_v1.head WHERE singleton FOR UPDATE;
    SELECT * INTO saved FROM ngen_lifecycle_v1.admission WHERE operation_id = p_operation;
    IF FOUND THEN
        IF saved.actor <> p_actor THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF saved.generation <> p_generation THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        -- The original market function checks the rest of the request on retry.
        RETURN ngen_market_v1.apply(p_operation, p_actor, p_action, p_side, p_listing, p_quantity, p_price);
    END IF;
    IF NOT EXISTS (SELECT 1 FROM ngen_lifecycle_v1.ship WHERE actor = p_actor
                   AND generation = p_generation AND state = 'live') THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;
    IF EXISTS (SELECT 1 FROM ngen_market_v1.history WHERE operation_id = p_operation) THEN
        RETURN jsonb_build_object('status', 'conflict');
    END IF;
    INSERT INTO ngen_lifecycle_v1.admission VALUES (p_operation, p_actor, p_generation);
    result := ngen_market_v1.apply(p_operation, p_actor, p_action, p_side, p_listing, p_quantity, p_price);
    IF result->>'status' IS DISTINCT FROM 'ok' THEN
        DELETE FROM ngen_lifecycle_v1.admission WHERE operation_id = p_operation;
    END IF;
    RETURN result;
END;
$$;

CREATE FUNCTION ngen_lifecycle_v1.apply(
    p_operation bigint, p_actor bigint, p_action text, p_generation bigint, p_wreck bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    vessel_state ngen_lifecycle_v1.ship%ROWTYPE;
    stored ngen_lifecycle_v1.history%ROWTYPE;
    canonical jsonb;
    units_moved bigint := 0;
    result jsonb;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_actor IS NULL OR p_actor <= 0 OR
       p_generation IS NULL OR p_generation <= 0 OR NOT coalesce(CASE
           WHEN p_action IN ('lock', 'destroy', 'recover') THEN p_wreck IS NULL
           WHEN p_action = 'salvage' THEN p_wreck > 0
       END, false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    canonical := jsonb_build_object('actor', p_actor, 'action', p_action, 'generation', p_generation,
                                    'wreck', p_wreck);
    -- Share the station's critical section with trades and factory reservations.
    PERFORM cursor FROM ngen_market_v1.head WHERE singleton FOR UPDATE;
    SELECT * INTO stored FROM ngen_lifecycle_v1.history WHERE operation_id = p_operation;
    IF FOUND THEN
        IF stored.request->'actor' IS DISTINCT FROM to_jsonb(p_actor) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF stored.request IS DISTINCT FROM canonical THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        RETURN stored.receipt;
    END IF;
    SELECT * INTO vessel_state FROM ngen_lifecycle_v1.ship WHERE actor = p_actor;
    IF NOT FOUND THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    IF vessel_state.generation <> p_generation THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;
    CASE
        WHEN p_action = 'lock' AND vessel_state.state = 'live' THEN
            vessel_state.state := 'pending';
        WHEN p_action = 'destroy' AND vessel_state.state = 'pending' THEN
            SELECT vessel INTO STRICT units_moved FROM ngen_market_v1.inventory WHERE actor = p_actor;
            UPDATE ngen_market_v1.inventory SET vessel = 0 WHERE actor = p_actor;
            INSERT INTO ngen_lifecycle_v1.wreck VALUES (p_actor, p_generation, units_moved);
            vessel_state.state := 'destroyed';
        WHEN p_action = 'recover' AND vessel_state.state = 'destroyed' THEN
            IF p_generation = 9223372036854775807 THEN
                RETURN jsonb_build_object('status', 'overflow');
            END IF;
            -- The empty hold is the only entitlement. No credit or equipment grant.
            vessel_state.generation := p_generation + 1;
            vessel_state.state := 'live';
        WHEN p_action = 'salvage' AND vessel_state.state = 'live' THEN
            SELECT units INTO units_moved FROM ngen_lifecycle_v1.wreck
                WHERE actor = p_actor AND generation = p_wreck;
            IF NOT FOUND OR units_moved = 0 THEN
                RETURN jsonb_build_object('status', 'empty');
            END IF;
            -- Leave room for all open sell holds to be cancelled, as for a fill.
            IF EXISTS (SELECT 1 FROM ngen_market_v1.inventory i WHERE i.actor = p_actor AND
                i.station::numeric + i.vessel + units_moved + coalesce((
                    SELECT sum(remaining) FROM ngen_market_v1.listing
                    WHERE maker = p_actor AND side = 'sell' AND state = 'open'
                ), 0) > 9223372036854775807) THEN
                RETURN jsonb_build_object('status', 'overflow');
            END IF;
            UPDATE ngen_lifecycle_v1.wreck SET units = 0 WHERE actor = p_actor AND generation = p_wreck;
            UPDATE ngen_market_v1.inventory SET vessel = vessel + units_moved WHERE actor = p_actor;
        ELSE RETURN jsonb_build_object('status', 'stale');
    END CASE;
    UPDATE ngen_lifecycle_v1.ship SET generation = vessel_state.generation, state = vessel_state.state
        WHERE actor = p_actor;
    -- Invalidate old snapshots without fabricating a market command.
    UPDATE ngen_market_v1.head SET cursor = cursor WHERE singleton;
    result := jsonb_build_object('status', 'ok', 'generation', vessel_state.generation,
                                 'state', vessel_state.state, 'units', units_moved);
    INSERT INTO ngen_lifecycle_v1.history VALUES (p_operation, canonical, result);
    RETURN result;
END;
$$;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_lifecycle_v1 FROM PUBLIC;

-- A market-only cut would lose the ship generation, pending intent and wrecks
-- even if all surviving cargo happened to be aboard at capture time.
CREATE OR REPLACE FUNCTION ngen_market_v1.require_recovery_scope() RETURNS void
LANGUAGE plpgsql STABLE SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    IF EXISTS (SELECT 1 FROM ngen_industry_v1.job) THEN
        RAISE EXCEPTION 'portable market recovery excludes manufacturing' USING ERRCODE = '55000';
    END IF;
    IF EXISTS (SELECT 1 FROM ngen_lifecycle_v1.ship) THEN
        RAISE EXCEPTION 'portable market recovery excludes vessel lifecycle' USING ERRCODE = '55000';
    END IF;
END;
$$;
COMMIT;
