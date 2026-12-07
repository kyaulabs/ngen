BEGIN;
CREATE SCHEMA ngen_property_v1;

-- Only the schema owner seeds the catalog, before serving commands. A principal
-- is an already authenticated individual, group or NPC, not a login credential.
CREATE TABLE ngen_property_v1.principal (
    id bigint PRIMARY KEY CHECK (id > 0),
    kind text NOT NULL CHECK (kind IN ('individual', 'group', 'npc')),
    UNIQUE (id, kind)
);

CREATE TABLE ngen_property_v1.parcel (
    id bigint PRIMARY KEY CHECK (id > 0),
    kind text NOT NULL CHECK (kind IN ('station', 'planet', 'moon', 'sector')),
    parent_id bigint,
    parent_kind text,
    protected boolean NOT NULL,
    registrar bigint NOT NULL,
    registrar_kind text GENERATED ALWAYS AS ('npc'::text) STORED,
    initial_owner bigint REFERENCES ngen_property_v1.principal,
    initial_stock bigint NOT NULL CHECK (initial_stock >= 0),
    owner bigint REFERENCES ngen_property_v1.principal,
    title_version bigint NOT NULL CHECK (title_version >= 0),
    remaining bigint NOT NULL CHECK (remaining BETWEEN 0 AND initial_stock),
    UNIQUE (id, kind),
    FOREIGN KEY (parent_id, parent_kind) REFERENCES ngen_property_v1.parcel (id, kind) MATCH FULL,
    FOREIGN KEY (registrar, registrar_kind) REFERENCES ngen_property_v1.principal (id, kind),
    CHECK (CASE kind
        WHEN 'sector' THEN parent_id IS NULL
        WHEN 'planet' THEN parent_id IS NOT NULL AND parent_kind = 'sector'
        WHEN 'moon' THEN parent_id IS NOT NULL AND parent_kind = 'planet'
        WHEN 'station' THEN parent_id IS NOT NULL AND parent_kind IN ('sector', 'planet', 'moon')
    END),
    CHECK ((owner IS NULL) = (title_version = 0)),
    CHECK (NOT protected OR (kind = 'sector' AND initial_owner IS NOT DISTINCT FROM registrar
                             AND owner IS NOT DISTINCT FROM registrar AND title_version = 1))
);

CREATE FUNCTION ngen_property_v1.initialize_parcel() RETURNS trigger
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
BEGIN
    NEW.owner := NEW.initial_owner;
    NEW.title_version := CASE WHEN NEW.owner IS NULL THEN 0 ELSE 1 END;
    NEW.remaining := NEW.initial_stock;
    RETURN NEW;
END;
$$;
CREATE TRIGGER initialize_parcel BEFORE INSERT ON ngen_property_v1.parcel
    FOR EACH ROW EXECUTE FUNCTION ngen_property_v1.initialize_parcel();

CREATE TABLE ngen_property_v1.entitlement (
    asset bigint NOT NULL REFERENCES ngen_property_v1.parcel,
    subject bigint NOT NULL REFERENCES ngen_property_v1.principal,
    kind text NOT NULL CHECK (kind IN ('access', 'resource')),
    version bigint NOT NULL CHECK (version > 0),
    active boolean NOT NULL,
    PRIMARY KEY (asset, subject, kind)
);

CREATE TABLE ngen_property_v1.head (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    cursor bigint NOT NULL DEFAULT 0 CHECK (cursor >= 0)
);
INSERT INTO ngen_property_v1.head DEFAULT VALUES;

CREATE TABLE ngen_property_v1.history (
    cursor bigint PRIMARY KEY CHECK (cursor > 0),
    operation_id bigint UNIQUE NOT NULL CHECK (operation_id > 0),
    request jsonb NOT NULL,
    receipt jsonb NOT NULL
);

-- The restricted caller is a trusted authority: it supplies the authenticated
-- actor, never a player-chosen principal. A success is durable only after COMMIT.
CREATE FUNCTION ngen_property_v1.apply(
    p_operation bigint, p_actor bigint, p_asset bigint, p_action text, p_version bigint,
    p_subject bigint, p_kind text, p_amount bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    canonical jsonb;
    previous ngen_property_v1.history%ROWTYPE;
    parcel ngen_property_v1.parcel%ROWTYPE;
    entitlement ngen_property_v1.entitlement%ROWTYPE;
    committed_cursor bigint;
    result jsonb;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_actor IS NULL OR p_actor <= 0 OR
       p_asset IS NULL OR p_asset <= 0 OR p_version IS NULL OR p_version < 0 OR NOT coalesce(
        CASE p_action
        WHEN 'claim' THEN p_subject > 0 AND p_kind IS NULL AND p_amount IS NULL
        WHEN 'transfer' THEN p_subject > 0 AND p_kind IS NULL AND p_amount IS NULL
        WHEN 'grant' THEN p_subject > 0 AND p_kind IN ('access', 'resource') AND p_amount IS NULL
        WHEN 'revoke' THEN p_subject > 0 AND p_kind IN ('access', 'resource') AND p_amount IS NULL
        WHEN 'extract' THEN p_subject IS NULL AND p_kind IS NULL AND p_amount > 0
        ELSE false
        END, false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    canonical := jsonb_build_object('actor', p_actor, 'asset', p_asset, 'action', p_action,
                                   'version', p_version, 'subject', p_subject, 'kind', p_kind, 'amount', p_amount);

    -- One short critical section serializes this bounded registry, including
    -- duplicate IDs across different assets. A changed head also makes a stale
    -- Repeatable Read transaction fail, rather than authorize from an old grant.
    SELECT cursor INTO STRICT committed_cursor FROM ngen_property_v1.head WHERE singleton FOR UPDATE;
    SELECT * INTO previous FROM ngen_property_v1.history WHERE operation_id = p_operation;
    IF FOUND THEN
        IF previous.request->'actor' IS DISTINCT FROM to_jsonb(p_actor) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF previous.request IS DISTINCT FROM canonical THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        RETURN previous.receipt;
    END IF;
    IF committed_cursor >= 4096 THEN
        RETURN jsonb_build_object('status', 'capacity');
    END IF;

    SELECT * INTO parcel FROM ngen_property_v1.parcel WHERE id = p_asset;
    IF NOT FOUND THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    IF p_subject IS NOT NULL AND NOT EXISTS (SELECT 1 FROM ngen_property_v1.principal WHERE id = p_subject) THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;

    IF p_action IN ('claim', 'transfer') THEN
        IF parcel.protected OR
           (p_action = 'claim' AND parcel.registrar <> p_actor) OR
           (p_action = 'transfer' AND parcel.owner IS DISTINCT FROM p_actor) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF parcel.title_version <> p_version OR (p_action = 'claim' AND parcel.owner IS NOT NULL) THEN
            RETURN jsonb_build_object('status', 'stale');
        END IF;
        IF parcel.owner = p_subject THEN
            RETURN jsonb_build_object('status', 'invalid');
        END IF;
        UPDATE ngen_property_v1.parcel SET owner = p_subject, title_version = title_version + 1
            WHERE id = p_asset RETURNING * INTO parcel;
    ELSIF p_action IN ('grant', 'revoke') THEN
        IF parcel.owner IS DISTINCT FROM p_actor THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        SELECT * INTO entitlement FROM ngen_property_v1.entitlement
            WHERE asset = p_asset AND subject = p_subject AND kind = p_kind;
        IF coalesce(entitlement.version, 0) <> p_version THEN
            RETURN jsonb_build_object('status', 'stale');
        END IF;
        IF coalesce(entitlement.active, false) = (p_action = 'grant') THEN
            RETURN jsonb_build_object('status', 'invalid');
        END IF;
        INSERT INTO ngen_property_v1.entitlement VALUES (p_asset, p_subject, p_kind, p_version + 1, p_action = 'grant')
            ON CONFLICT (asset, subject, kind) DO UPDATE SET version = excluded.version, active = excluded.active
            RETURNING * INTO entitlement;
    ELSE
        SELECT * INTO entitlement FROM ngen_property_v1.entitlement
            WHERE asset = p_asset AND subject = p_actor AND kind = 'resource';
        IF NOT coalesce(entitlement.active, false) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF entitlement.version <> p_version THEN
            RETURN jsonb_build_object('status', 'stale');
        END IF;
        IF parcel.remaining < p_amount THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        UPDATE ngen_property_v1.parcel SET remaining = remaining - p_amount
            WHERE id = p_asset RETURNING * INTO parcel;
    END IF;

    committed_cursor := committed_cursor + 1;
    UPDATE ngen_property_v1.head SET cursor = committed_cursor WHERE singleton;
    result := jsonb_build_object('status', 'ok', 'cursor', committed_cursor, 'owner', parcel.owner,
        'title_version', parcel.title_version, 'grant_version', entitlement.version,
        'issued', coalesce(p_amount, 0), 'remaining', parcel.remaining);
    INSERT INTO ngen_property_v1.history VALUES (committed_cursor, p_operation, canonical, result);
    RETURN result;
END;
$$;

-- Capture only the immutable seed catalog and committed operations. Never
-- restore arbitrary materialized balances, owners, versions or entitlements.
CREATE FUNCTION ngen_property_v1.capture() RETURNS jsonb
LANGUAGE plpgsql STABLE SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    snapshot jsonb;
BEGIN
    SELECT jsonb_build_object(
        'format', 'ngen-property-1', 'through', cursor,
        'principals', (SELECT coalesce(jsonb_agg(p ORDER BY id), '[]')
                       FROM (SELECT * FROM ngen_property_v1.principal ORDER BY id LIMIT 4097) p),
        'parcels', (SELECT coalesce(jsonb_agg(p ORDER BY id), '[]') FROM (
            SELECT id, kind, parent_id, parent_kind, protected, registrar, initial_owner, initial_stock
            FROM ngen_property_v1.parcel ORDER BY id LIMIT 4097) p),
        'history', (SELECT coalesce(jsonb_agg(h ORDER BY cursor), '[]')
                    FROM (SELECT * FROM ngen_property_v1.history ORDER BY cursor LIMIT 4097) h)
    ) INTO STRICT snapshot FROM ngen_property_v1.head WHERE singleton;
    IF jsonb_array_length(snapshot->'principals') > 4096 OR jsonb_array_length(snapshot->'parcels') > 4096 OR
       jsonb_array_length(snapshot->'history') > 4096 THEN
        RAISE EXCEPTION 'property checkpoint exceeds record budget' USING ERRCODE = '54000';
    END IF;
    RETURN snapshot;
END;
$$;

CREATE FUNCTION ngen_property_v1.restore(checkpoint jsonb) RETURNS bigint
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    cut bigint := (checkpoint->>'through')::bigint;
    event jsonb;
    recorded ngen_property_v1.history%ROWTYPE;
    expected_cursor bigint := 0;
    staging_cursor bigint;
    result jsonb;
BEGIN
    IF checkpoint->>'format' IS DISTINCT FROM 'ngen-property-1' OR cut IS NULL OR cut NOT BETWEEN 0 AND 4096 OR
       EXISTS (SELECT 1 FROM unnest(ARRAY['principals', 'parcels', 'history']) AS field
               WHERE jsonb_typeof(checkpoint->field) IS DISTINCT FROM 'array') THEN
        RAISE EXCEPTION 'invalid property checkpoint' USING ERRCODE = '22023';
    END IF;
    IF jsonb_array_length(checkpoint->'principals') > 4096 OR jsonb_array_length(checkpoint->'parcels') > 4096 OR
       jsonb_array_length(checkpoint->'history') <> cut THEN
        RAISE EXCEPTION 'invalid property checkpoint size' USING ERRCODE = '22023';
    END IF;

    SELECT cursor INTO STRICT staging_cursor FROM ngen_property_v1.head WHERE singleton FOR UPDATE;
    IF staging_cursor <> 0 OR EXISTS (SELECT 1 FROM ngen_property_v1.principal) THEN
        RAISE EXCEPTION 'restore requires an empty property registry' USING ERRCODE = '55000';
    END IF;
    -- Even a catalog-only restore must invalidate earlier snapshots of staging.
    IF cut = 0 THEN
        UPDATE ngen_property_v1.head SET cursor = 0 WHERE singleton;
    END IF;
    INSERT INTO ngen_property_v1.principal
        SELECT * FROM jsonb_populate_recordset(NULL::ngen_property_v1.principal, checkpoint->'principals');
    INSERT INTO ngen_property_v1.parcel (id, kind, parent_id, parent_kind, protected, registrar, initial_owner, initial_stock)
        SELECT id, kind, parent_id, parent_kind, protected, registrar, initial_owner, initial_stock
        FROM jsonb_populate_recordset(NULL::ngen_property_v1.parcel, checkpoint->'parcels');

    FOR event IN SELECT value FROM jsonb_array_elements(checkpoint->'history') LOOP
        expected_cursor := expected_cursor + 1;
        recorded := jsonb_populate_record(NULL::ngen_property_v1.history, event);
        SELECT ngen_property_v1.apply(recorded.operation_id, actor, asset, action, version, subject, kind, amount)
            INTO result FROM jsonb_to_record(recorded.request) AS inputs(
                actor bigint, asset bigint, action text, version bigint, subject bigint, kind text, amount bigint);
        IF recorded.cursor IS DISTINCT FROM expected_cursor OR
           (result->>'cursor')::bigint IS DISTINCT FROM expected_cursor OR
           result IS DISTINCT FROM recorded.receipt OR NOT EXISTS (
               SELECT 1 FROM ngen_property_v1.history AS h WHERE h.cursor = expected_cursor
                 AND h.request = recorded.request) THEN
            RAISE EXCEPTION 'invalid historical receipt or order' USING ERRCODE = '22023';
        END IF;
    END LOOP;
    RETURN cut;
END;
$$;

REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_property_v1 FROM PUBLIC;
COMMIT;
