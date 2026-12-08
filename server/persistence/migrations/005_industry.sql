BEGIN;
CREATE SCHEMA ngen_industry_v1;

-- One fixed recipe: three ore units become one part after ten seconds.
-- Reserving inputs removes them from the actor's available station stock.
CREATE TABLE ngen_industry_v1.job (
    id bigint PRIMARY KEY CHECK (id > 0),
    actor bigint NOT NULL REFERENCES ngen_market_v1.inventory,
    observed_ms bigint NOT NULL CHECK (observed_ms >= 0),
    progress_ms bigint NOT NULL DEFAULT 0 CHECK (progress_ms BETWEEN 0 AND 10000),
    reserved bigint GENERATED ALWAYS AS (CASE WHEN progress_ms < 10000 THEN 3 ELSE 0 END) STORED
);
CREATE UNIQUE INDEX one_active_job ON ngen_industry_v1.job (actor) WHERE progress_ms < 10000;
CREATE TABLE ngen_industry_v1.output (
    job bigint PRIMARY KEY REFERENCES ngen_industry_v1.job,
    parts bigint NOT NULL CHECK (parts = 1)
);
CREATE TABLE ngen_industry_v1.history (
    operation_id bigint PRIMARY KEY CHECK (operation_id > 0),
    request jsonb NOT NULL,
    receipt jsonb NOT NULL
);

-- Only a trusted factory worker may supply actor and wall-clock samples.
CREATE FUNCTION ngen_industry_v1.apply(
    p_operation bigint, p_actor bigint, p_action text, p_job bigint, p_observed_ms bigint
) RETURNS jsonb
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
    canonical jsonb;
    stored ngen_industry_v1.history%ROWTYPE;
    job_state ngen_industry_v1.job%ROWTYPE;
    available bigint;
    elapsed bigint;
    issued bigint := 0;
    clock_event text := 'none';
    result jsonb;
BEGIN
    IF p_operation IS NULL OR p_operation <= 0 OR p_actor IS NULL OR p_actor <= 0 OR
       p_observed_ms IS NULL OR p_observed_ms < 0 OR NOT coalesce(
           (p_action = 'start' AND p_job IS NULL) OR (p_action = 'advance' AND p_job > 0), false) THEN
        RETURN jsonb_build_object('status', 'invalid');
    END IF;
    canonical := jsonb_build_object('actor', p_actor, 'action', p_action, 'job', p_job, 'observed_ms', p_observed_ms);

    -- Use the station lock for input admission so an order, withdrawal and
    -- factory job cannot each reserve the same available ore.
    PERFORM cursor FROM ngen_market_v1.head WHERE singleton FOR UPDATE;
    SELECT * INTO stored FROM ngen_industry_v1.history WHERE operation_id = p_operation;
    IF FOUND THEN
        IF stored.request->'actor' IS DISTINCT FROM to_jsonb(p_actor) THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF stored.request IS DISTINCT FROM canonical THEN
            RETURN jsonb_build_object('status', 'conflict');
        END IF;
        RETURN stored.receipt;
    END IF;

    IF p_action = 'start' THEN
        SELECT station INTO available FROM ngen_market_v1.inventory WHERE actor = p_actor;
        IF NOT FOUND THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF EXISTS (SELECT 1 FROM ngen_industry_v1.job WHERE actor = p_actor AND progress_ms < 10000) THEN
            RETURN jsonb_build_object('status', 'active');
        END IF;
        IF available < 3 THEN
            RETURN jsonb_build_object('status', 'insufficient');
        END IF;
        UPDATE ngen_market_v1.inventory SET station = station - 3 WHERE actor = p_actor;
        INSERT INTO ngen_industry_v1.job (id, actor, observed_ms) VALUES (p_operation, p_actor, p_observed_ms)
            RETURNING * INTO job_state;
    ELSE
        SELECT * INTO job_state FROM ngen_industry_v1.job WHERE id = p_job AND actor = p_actor;
        IF NOT FOUND THEN
            RETURN jsonb_build_object('status', 'denied');
        END IF;
        IF job_state.progress_ms = 10000 THEN
            RETURN jsonb_build_object('status', 'finished');
        END IF;
        IF p_observed_ms < job_state.observed_ms THEN
            clock_event := 'backward';
        ELSIF p_observed_ms > job_state.observed_ms THEN
            elapsed := p_observed_ms - job_state.observed_ms;
            IF elapsed > 4000 THEN
                clock_event := 'capped';
            END IF;
            -- Consume the full observed gap even when only its cap counts.
            UPDATE ngen_industry_v1.job SET observed_ms = p_observed_ms,
                progress_ms = least(10000, progress_ms + least(4000, elapsed))
                WHERE id = p_job AND progress_ms < 10000 RETURNING * INTO STRICT job_state;
            IF job_state.progress_ms = 10000 THEN
                INSERT INTO ngen_industry_v1.output VALUES (p_job, 1);
                issued := 1;
            END IF;
        END IF;
    END IF;

    -- Invalidate older snapshots without adding an event to the market journal.
    UPDATE ngen_market_v1.head SET cursor = cursor WHERE singleton;
    result := jsonb_build_object('status', 'ok', 'job', job_state.id, 'progress_ms', job_state.progress_ms,
                                'observed_ms', job_state.observed_ms, 'reserved', job_state.reserved,
                                'issued', issued, 'clock_event', clock_event);
    INSERT INTO ngen_industry_v1.history VALUES (p_operation, canonical, result);
    RETURN result;
END;
$$;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA ngen_industry_v1 FROM PUBLIC;
COMMIT;
