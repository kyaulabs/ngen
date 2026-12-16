BEGIN;

-- The registry head orders these events with ordinary transfers and grants.
-- The latest contest event at the CURRENT title version is authoritative:
-- no separate mutable challenger, child ownership or resource projection.
CREATE FUNCTION ngen_property_v1.contest(
    p_operation bigint, p_actor bigint, p_asset bigint, p_action text, p_version bigint,
    p_contest bigint, p_winner bigint
) RETURNS jsonb
LANGUAGE plpgsql SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    canonical jsonb;
    previous ngen_property_v1.history%ROWTYPE;
    parcel ngen_property_v1.parcel%ROWTYPE;
    committed_cursor bigint;
    active bigint;
    challenger bigint;
    result jsonb;
BEGIN
    IF NOT coalesce(p_operation > 0 AND p_actor > 0 AND p_asset > 0 AND p_version > 0 AND
                    p_contest > 0 AND CASE p_action
                        WHEN 'challenge' THEN p_contest = p_operation AND p_winner IS NULL
                        WHEN 'surrender' THEN p_winner IS NULL
                        WHEN 'result' THEN p_winner > 0
                        ELSE false END, false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    canonical := jsonb_build_object('actor', p_actor, 'asset', p_asset, 'action', p_action,
                                   'version', p_version, 'contest', p_contest, 'winner', p_winner);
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
    IF NOT FOUND OR parcel.kind <> 'sector' OR parcel.protected OR parcel.owner IS NULL THEN
        RETURN jsonb_build_object('status', 'denied');
    END IF;
    IF parcel.title_version <> p_version THEN
        RETURN jsonb_build_object('status', 'stale');
    END IF;
    SELECT * INTO previous FROM ngen_property_v1.history
        WHERE request->>'action' IN ('challenge', 'result', 'surrender') AND
              request @> jsonb_build_object('asset', p_asset, 'version', p_version)
        ORDER BY cursor DESC LIMIT 1;
    IF previous.request->>'action' = 'challenge' THEN
        active := previous.operation_id;
        challenger := (previous.request->>'actor')::bigint;
    END IF;

    IF p_action = 'challenge' THEN
        IF p_actor = parcel.owner OR NOT EXISTS (
            SELECT FROM ngen_property_v1.principal WHERE id = p_actor AND kind IN ('individual','group')) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF active IS NOT NULL THEN
            RETURN jsonb_build_object('status', 'busy');
        END IF;
        challenger := p_actor;
    ELSE
        IF p_contest IS DISTINCT FROM active THEN
            RETURN jsonb_build_object('status', 'stale');
        END IF;
        IF (p_action = 'surrender' AND p_actor <> parcel.owner) OR
           (p_action = 'result' AND (p_actor <> parcel.registrar OR p_winner NOT IN (parcel.owner, challenger))) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF p_action = 'surrender' OR p_winner = challenger THEN
            UPDATE ngen_property_v1.parcel SET owner = challenger, title_version = title_version + 1
                WHERE id = p_asset RETURNING * INTO parcel;
        END IF;
    END IF;

    committed_cursor := committed_cursor + 1;
    UPDATE ngen_property_v1.head SET cursor = committed_cursor WHERE singleton;
    result := jsonb_build_object('status', 'ok', 'cursor', committed_cursor, 'owner', parcel.owner,
        'title_version', parcel.title_version, 'contest', p_contest, 'challenger', challenger);
    INSERT INTO ngen_property_v1.history VALUES (committed_cursor, p_operation, canonical, result);
    RETURN result;
END;
$$;

CREATE FUNCTION ngen_property_v1.challenge(bigint, bigint, bigint, bigint) RETURNS jsonb
LANGUAGE sql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
    SELECT ngen_property_v1.contest($1, $2, $3, 'challenge', $4, $1, NULL)
$$;
CREATE FUNCTION ngen_property_v1.surrender(bigint, bigint, bigint, bigint, bigint) RETURNS jsonb
LANGUAGE sql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
    SELECT ngen_property_v1.contest($1, $2, $3, 'surrender', $4, $5, NULL)
$$;
-- Only the trusted authority that verified the outcome can report it.
CREATE FUNCTION ngen_property_v1.resolve(bigint, bigint, bigint, bigint, bigint, bigint) RETURNS jsonb
LANGUAGE sql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
    SELECT ngen_property_v1.contest($1, $2, $3, 'result', $4, $5, $6)
$$;
REVOKE EXECUTE ON FUNCTION ngen_property_v1.contest(bigint,bigint,bigint,text,bigint,bigint,bigint),
    ngen_property_v1.surrender(bigint,bigint,bigint,bigint,bigint),
    ngen_property_v1.resolve(bigint,bigint,bigint,bigint,bigint,bigint),
    ngen_property_v1.challenge(bigint,bigint,bigint,bigint) FROM PUBLIC;

-- The host supplies the starter sector from its trusted manifest. This route
-- grants neither entry to a private child facility nor extraction rights.
CREATE FUNCTION ngen_property_v1.starter_access(p_actor bigint, p_sector bigint) RETURNS boolean
LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
    SELECT EXISTS (SELECT FROM ngen_property_v1.principal WHERE id = p_actor AND kind = 'individual')
       AND EXISTS (SELECT FROM ngen_property_v1.parcel
                   WHERE id = p_sector AND kind = 'sector' AND protected AND owner = registrar)
$$;
REVOKE EXECUTE ON FUNCTION ngen_property_v1.starter_access(bigint,bigint) FROM PUBLIC;

-- Upgrade the existing owner-only replay entry point in place. Preserve 003's
-- seed, size and receipt checks; dispatch the three new historical requests
-- through the same validation and serialization as live operations.
CREATE OR REPLACE FUNCTION ngen_property_v1.restore(checkpoint jsonb) RETURNS bigint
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
        IF recorded.request->>'action' IN ('challenge', 'result', 'surrender') THEN
            SELECT ngen_property_v1.contest(recorded.operation_id, actor, asset, action, version, contest, winner)
                INTO result FROM jsonb_to_record(recorded.request) AS inputs(
                    actor bigint, asset bigint, action text, version bigint, contest bigint, winner bigint);
        ELSE
            SELECT ngen_property_v1.apply(recorded.operation_id, actor, asset, action, version, subject, kind, amount)
                INTO result FROM jsonb_to_record(recorded.request) AS inputs(
                    actor bigint, asset bigint, action text, version bigint, subject bigint, kind text, amount bigint);
        END IF;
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
COMMIT;
