-- Маршрут пары (from, to) леджера БЕЗ учёта даты — то, что rate_fallback раньше
-- выяснял заново на каждую операцию (wallet-api#51, продолжение wallet-report#29).
--
-- От даты зависит только сам курс, а «как считать курс» — от тройки
-- (леджер, из, в): есть ли прямой курс на любую дату, цела ли цепочка явного
-- маршрута, есть ли USD. Поэтому функция не принимает дату и не читает
-- currency_pair_rate по датам; v_operation_eq зовёт её боковым соединением по
-- (леджер, валюта операции, валюта эквивалента), и планировщик кэширует результат
-- узлом Memoize — один раз на тройку в пределах запроса, а не на операцию.
--
-- Строки результата:
--   нет строки — курса нет и быть не может: нет ни прямого курса, ни маршрута,
--                ни живого кросса через USD (v_operation_eq такую пару не считает
--                на дату вовсе);
--   kind = 0   — прямой курс существует хотя бы на какую-то дату: он
--                приоритетнее любого маршрута, даже если все его курсы позже даты —
--                курс на дату даёт rate_direct, маршрута нет;
--   kind = 1   — явный маршрут леджера: цепочка шагов без разрывов (номера подряд
--                с 1, шаги стыкуются, концы = from/to; пары и валюты шагов
--                живы). pairs/revs — пары и признак «обратный шаг» по порядку,
--                flip — маршрут задан от `to` к `from` (курс = 1 / произведение).
--                Маршрут БЛОКИРУЕТ USD, даже когда курса по нему на дату нет;
--   kind = 2   — кросс через USD: from -> USD -> to; usd — валюта USD, видимая
--                леджеру (своя перекрывает общую); у обоих плеч есть курс хотя бы на
--                какую-то дату. Для самой USD кросса нет.
-- Курс на дату по такой строке считает rate_by_route.
CREATE FUNCTION rate_route(p_ledger uuid, p_from uuid, p_to uuid)
RETURNS TABLE (kind smallint, usd uuid, pairs uuid[], revs boolean[], flip boolean)
LANGUAGE plpgsql
STABLE
ROWS 1
AS $$
DECLARE
    v_n     int;
    v_rf    uuid;
    v_rt    uuid;
    v_ok    boolean;
    v_cnt   int;
    v_at    uuid;
    v_pairs uuid[] := '{}';
    v_revs  boolean[] := '{}';
    v_usd   uuid;
    s       record;
BEGIN
    -- 0. прямой курс есть (хоть на какую-то дату) — маршрута нет вовсе. Прямая или обратная пара с живым
    -- курсом на любую дату либо тождественный курс валюты; те же условия, что в rate_direct.
    IF EXISTS (SELECT 1
                 FROM currency_pair cp
                WHERE cp.deleted_at IS NULL
                  AND ((cp.base_currency_uuid = p_from AND cp.quote_currency_uuid = p_to)
                    OR (cp.base_currency_uuid = p_to   AND cp.quote_currency_uuid = p_from))
                  AND (cp.ledger_id IS NULL OR cp.ledger_id = p_ledger)
                  AND EXISTS (SELECT 1 FROM currency c WHERE c.uuid = cp.base_currency_uuid  AND c.deleted_at IS NULL)
                  AND EXISTS (SELECT 1 FROM currency c WHERE c.uuid = cp.quote_currency_uuid AND c.deleted_at IS NULL)
                  AND EXISTS (SELECT 1
                                FROM currency_pair_rate r
                               WHERE r.currency_pair_uuid = cp.uuid AND r.deleted_at IS NULL
                                 AND (cp.ledger_id IS NULL OR r.ledger_id IS NULL OR r.ledger_id = cp.ledger_id)
                                 AND (COALESCE(r.ledger_id, cp.ledger_id) IS NULL
                                      OR COALESCE(r.ledger_id, cp.ledger_id) = p_ledger)))
       OR (p_from = p_to AND EXISTS (SELECT 1 FROM currency c
                                      WHERE c.uuid = p_from AND c.deleted_at IS NULL
                                        AND (c.ledger_id IS NULL OR c.ledger_id = p_ledger))) THEN
        kind := 0; usd := NULL; pairs := NULL; revs := NULL; flip := false;
        RETURN NEXT;
        RETURN;
    END IF;

    -- 1. явный маршрут (в любом порядке from/to; у любого маршрута есть шаг 1)
    SELECT cc.from_currency_uuid, cc.to_currency_uuid INTO v_rf, v_rt
      FROM currency_conversion cc
     WHERE cc.ledger_id = p_ledger AND cc.deleted_at IS NULL AND cc.num = 1
       AND ((cc.from_currency_uuid = p_from AND cc.to_currency_uuid = p_to)
         OR (cc.from_currency_uuid = p_to   AND cc.to_currency_uuid = p_from))
     LIMIT 1;
    IF FOUND THEN
        SELECT count(*) INTO v_n
          FROM currency_conversion cc
         WHERE cc.ledger_id = p_ledger AND cc.deleted_at IS NULL
           AND cc.from_currency_uuid = v_rf AND cc.to_currency_uuid = v_rt;
        v_at := v_rf; v_ok := true; v_cnt := 0;
        FOR s IN
            SELECT cc.num, cc.is_reverse, cc.currency_pair_uuid,
                   p.base_currency_uuid AS b, p.quote_currency_uuid AS q
              FROM currency_conversion cc
              JOIN currency_pair p ON p.uuid = cc.currency_pair_uuid AND p.deleted_at IS NULL
                                  AND (p.ledger_id IS NULL OR p.ledger_id = p_ledger)
              JOIN currency cb ON cb.uuid = p.base_currency_uuid  AND cb.deleted_at IS NULL
              JOIN currency cq ON cq.uuid = p.quote_currency_uuid AND cq.deleted_at IS NULL
             WHERE cc.ledger_id = p_ledger AND cc.deleted_at IS NULL
               AND cc.from_currency_uuid = v_rf AND cc.to_currency_uuid = v_rt
             ORDER BY cc.num
        LOOP
            v_cnt := v_cnt + 1;
            IF s.num <> v_cnt OR (CASE WHEN s.is_reverse THEN s.q ELSE s.b END) <> v_at THEN
                v_ok := false;
                EXIT;
            END IF;
            v_at := CASE WHEN s.is_reverse THEN s.b ELSE s.q END;
            v_pairs := v_pairs || s.currency_pair_uuid;
            v_revs  := v_revs || s.is_reverse;
        END LOOP;
        IF v_ok AND v_cnt = v_n AND v_at = v_rt THEN
            -- структурно валидный маршрут: курс по нему на дату либо есть, либо нет — USD не подставляется
            kind := 1; usd := NULL; pairs := v_pairs; revs := v_revs; flip := (v_rf <> p_from);
            RETURN NEXT;
            RETURN;
        END IF;
    END IF;

    -- 2. кросс через USD
    SELECT c.uuid INTO v_usd
      FROM currency c
     WHERE c.iso_code = 'USD' AND c.deleted_at IS NULL
       AND (c.ledger_id IS NULL OR c.ledger_id = p_ledger)
     ORDER BY (c.ledger_id IS NULL)
     LIMIT 1;
    IF v_usd IS NULL OR p_from = v_usd OR p_to = v_usd THEN RETURN; END IF;
    -- Кросс возможен, только если у обоих плеч есть курс хоть на какую-то дату: иначе rate_by_route пуст на
    -- любую дату и считать его на каждую операцию незачем (самый частый случай — валюта вообще без курсов).
    IF NOT EXISTS (SELECT 1 FROM rate_direct(p_ledger, p_from, v_usd, 'infinity'::date))
       OR NOT EXISTS (SELECT 1 FROM rate_direct(p_ledger, v_usd, p_to, 'infinity'::date)) THEN
        RETURN;
    END IF;
    kind := 2; usd := v_usd; pairs := NULL; revs := NULL; flip := false;
    RETURN NEXT;
END
$$;

COMMENT ON FUNCTION rate_route(uuid, uuid, uuid) IS
    'Как считать курс from -> to леджера без прямого курса, независимо от даты: kind 1 — явный маршрут, 2 — кросс через USD, нет строки — курса нет. Курс на дату — rate_by_route.';
