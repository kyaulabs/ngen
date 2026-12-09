BEGIN;
CREATE SCHEMA ngen_faction_v1;

-- Owner-authored configuration for one outpost and one eligible recruit.
-- Version 0 waits, 1 supplies, 2 holds, and 3 records loss. The supply job
-- stays attached after loss; its one output can be spent only once here.
CREATE TABLE ngen_faction_v1.outpost (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    sector bigint NOT NULL REFERENCES ngen_property_v1.parcel,
    npc bigint NOT NULL REFERENCES ngen_market_v1.inventory,
    npc_kind text GENERATED ALWAYS AS ('npc'::text) STORED,
    recruit bigint NOT NULL REFERENCES ngen_property_v1.principal,
    version bigint NOT NULL DEFAULT 0 CHECK (version BETWEEN 0 AND 3),
    job bigint UNIQUE REFERENCES ngen_industry_v1.job,
    FOREIGN KEY (npc, npc_kind) REFERENCES ngen_property_v1.principal (id, kind),
    CHECK (npc <> recruit),
    CHECK ((version = 0) = (job IS NULL))
);
CREATE TABLE ngen_faction_v1.history (
    operation_id bigint PRIMARY KEY CHECK (operation_id > 0),
    request jsonb NOT NULL,
    receipt jsonb NOT NULL
);
CREATE TABLE ngen_faction_v1.reward (
    version bigint PRIMARY KEY CHECK (version IN (2, 3)),
    actor bigint NOT NULL REFERENCES ngen_property_v1.principal,
    receipt jsonb NOT NULL
);

-- The authored sector must be lawless, regardless of its title holder.
CREATE VIEW ngen_faction_v1.site AS
    SELECT t.*, CASE t.version WHEN 2 THEN 'patrol' WHEN 3 THEN 'relief' END AS contract
    FROM ngen_faction_v1.outpost t
    JOIN ngen_property_v1.parcel p ON p.id = t.sector AND p.kind = 'sector' AND NOT p.protected;

CREATE FUNCTION ngen_faction_v1.snapshot() RETURNS jsonb
LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
    SELECT jsonb_build_object('sector', t.sector, 'npc', t.npc, 'phase', t.version, 'version', t.version,
        'job', t.job, 'contract', t.contract, 'part_spent', t.version >= 2,
        'signal', CASE
            WHEN t.version = 0 AND i.station >= 3 THEN 1
            WHEN t.version = 1 AND EXISTS (SELECT 1 FROM ngen_industry_v1.output o WHERE o.job = t.job) THEN 2
            ELSE 0 END)
    FROM ngen_faction_v1.site t JOIN ngen_market_v1.inventory i ON i.actor = t.npc;
$$;

-- A trusted strategic owner proposes at most one action per observation. In
-- particular, withdraw is that owner's report of a native loss, not client input.
CREATE FUNCTION ngen_faction_v1.apply(p_operation bigint, p_version bigint, p_action text, p_observed_ms bigint)
RETURNS jsonb LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    t ngen_faction_v1.site%ROWTYPE;
    saved ngen_faction_v1.history%ROWTYPE;
    request jsonb;
    receipt jsonb;
    supply bigint;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_version IS NULL OR p_version NOT BETWEEN 0 AND 3 OR
       NOT coalesce(CASE WHEN p_action = 'produce' THEN p_observed_ms >= 0
                         WHEN p_action IN ('establish', 'withdraw') THEN p_observed_ms IS NULL END, false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    -- Serialize plan/withdrawal and reward writes on the same singleton row,
    -- without locking or mutating the property registry.
    PERFORM 1 FROM ngen_faction_v1.outpost WHERE singleton FOR UPDATE;
    SELECT * INTO t FROM ngen_faction_v1.site WHERE singleton;
    IF NOT FOUND THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    request := jsonb_build_array(p_version, p_action, p_observed_ms);
    SELECT * INTO saved FROM ngen_faction_v1.history WHERE operation_id = p_operation;
    IF FOUND THEN
        IF saved.request IS DISTINCT FROM request THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        RETURN saved.receipt;
    END IF;
    IF t.version <> p_version THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;

    supply := t.job;
    CASE
        WHEN p_action = 'produce' AND t.version = 0 THEN
            -- Industry shares the station lock with market transfers; reserve
            -- the ore via that adapter, never copy its job or output.
            PERFORM cursor FROM ngen_market_v1.head WHERE singleton FOR UPDATE;
            IF EXISTS (SELECT 1 FROM ngen_industry_v1.history WHERE operation_id = p_operation) THEN
                RETURN jsonb_build_object('status', 'conflict');
            END IF;
            receipt := ngen_industry_v1.apply(p_operation, t.npc, 'start', NULL, p_observed_ms);
            IF receipt->>'status' <> 'ok' THEN
                RETURN receipt;
            END IF;
            supply := p_operation;
        WHEN p_action = 'establish' AND t.version = 1 AND EXISTS (
            SELECT 1 FROM ngen_industry_v1.output WHERE job = t.job
        ) THEN NULL;
        WHEN p_action = 'withdraw' AND t.version = 2 THEN NULL;
        ELSE RETURN jsonb_build_object('status', 'denied');
    END CASE;
    UPDATE ngen_faction_v1.outpost SET version = version + 1, job = supply WHERE singleton;
    receipt := jsonb_build_object('status', 'ok', 'version', t.version + 1, 'job', supply,
                                  'contract', CASE t.version WHEN 1 THEN 'patrol' WHEN 2 THEN 'relief' END,
                                  'part_spent', t.version >= 1);
    INSERT INTO ngen_faction_v1.history VALUES (p_operation, request, receipt);
    RETURN receipt;
END;
$$;

-- The career owner supplies the authenticated recruit and whether their
-- fixture encounter cleared. No player may submit that result directly.
CREATE FUNCTION ngen_faction_v1.complete(p_actor bigint, p_version bigint, p_cleared boolean)
RETURNS jsonb LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    t ngen_faction_v1.site%ROWTYPE;
    receipt jsonb;
BEGIN
    IF p_actor IS NULL OR p_actor <= 0 OR p_version IS NULL OR p_version NOT BETWEEN 0 AND 3 OR
       p_cleared IS NULL THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    PERFORM 1 FROM ngen_faction_v1.outpost WHERE singleton FOR UPDATE;
    SELECT * INTO t FROM ngen_faction_v1.site WHERE singleton;
    IF NOT FOUND OR t.recruit <> p_actor THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    IF NOT p_cleared THEN
        RETURN jsonb_build_object('status', 'incomplete');
    END IF;
    SELECT r.receipt INTO receipt FROM ngen_faction_v1.reward r WHERE r.version = p_version AND r.actor = p_actor;
    IF FOUND THEN
        RETURN receipt;
    END IF;
    IF t.version <> p_version THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;
    IF t.contract IS NULL THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    receipt := jsonb_build_object('status', 'ok', 'version', p_version, 'contract', t.contract, 'commendation', 1);
    INSERT INTO ngen_faction_v1.reward VALUES (p_version, p_actor, receipt);
    RETURN receipt;
END;
$$;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_faction_v1 FROM PUBLIC;
COMMIT;
