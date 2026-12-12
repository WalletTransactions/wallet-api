-- Курс на дату по строке rate_route (маршрут уже разобран, здесь только даты).
--
--   kind = 1 — произведение курсов шагов маршрута; каждый шаг — последний курс не
--              позже даты независимо от других (леджер поверх общего при равных
--              датах); нет курса у какого-либо шага — курса нет (USD не
--              подставляется). flip — маршрут задан от `to` к `from`: курс 1 / произведение.
--   kind = 2 — кросс через USD: from -> USD -> to по двум прямым курсам rate_direct,
--              плечи по очереди (нет первого — второе не считаем).
-- rate_date — наибольшая из дат использованных курсов (дата, на которую составной
-- курс последний раз менялся). NULL в kind — пусто.
CREATE FUNCTION rate_by_route(p_ledger uuid, p_from uuid, p_to uuid, p_date date,
                              p_kind smallint, p_usd uuid, p_pairs uuid[], p_revs boolean[], p_flip boolean)
RETURNS TABLE (rate_date date, rate numeric)
LANGUAGE plpgsql
STABLE
ROWS 1
AS $$
DECLARE
    v_prod numeric := 1;
    v_max  date := DATE '2000-01-01';
    v_ad   date;
    v_ar   numeric;
    v_bd   date;
    v_br   numeric;
    x      record;
    i      int;
BEGIN
    IF p_kind = 1 THEN
        FOR i IN 1 .. COALESCE(cardinality(p_pairs), 0) LOOP
            SELECT r."date" AS d, CASE WHEN p_revs[i] THEN 1.0 / r.rate ELSE r.rate END AS step_rate
              INTO x
              FROM currency_pair_rate r
             WHERE r.currency_pair_uuid = p_pairs[i] AND r.deleted_at IS NULL
               AND (r.ledger_id IS NULL OR r.ledger_id = p_ledger) AND r."date" <= p_date
             ORDER BY r."date" DESC, (r.ledger_id IS NULL)
             LIMIT 1;
            IF NOT FOUND THEN RETURN; END IF;
            v_prod := v_prod * x.step_rate;
            v_max := greatest(v_max, x.d);
        END LOOP;
        rate_date := v_max;
        rate := CASE WHEN p_flip THEN 1.0 / v_prod ELSE v_prod END;
        RETURN NEXT;
    ELSIF p_kind = 2 THEN
        SELECT d."date", d.rate INTO v_ad, v_ar FROM rate_direct(p_ledger, p_from, p_usd, p_date) d;
        IF NOT FOUND THEN RETURN; END IF;
        SELECT d."date", d.rate INTO v_bd, v_br FROM rate_direct(p_ledger, p_usd, p_to, p_date) d;
        IF NOT FOUND THEN RETURN; END IF;
        rate_date := greatest(v_ad, v_bd);
        rate := v_ar * v_br;
        RETURN NEXT;
    END IF;
END
$$;

COMMENT ON FUNCTION rate_by_route(uuid, uuid, uuid, date, smallint, uuid, uuid[], boolean[], boolean) IS
    'Курс на дату по разобранному маршруту (строке rate_route): произведение шагов явного маршрута или кросс через USD; нет курса — пусто.';
