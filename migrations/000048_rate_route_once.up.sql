-- Change rate-route-once (wallet-api#51, продолжение wallet-report#29): маршрут пары считается один раз
-- на (леджер, из, в) в пределах запроса, а не на операцию.
--
-- Было: v_operation_eq на каждую операцию без прямого курса звал rate_on -> rate_fallback (plpgsql): шаг 0
-- «есть ли прямой курс на любую дату», поиск явного маршрута и его проверка, поиск USD, затем плечи кросса.
-- Но ответ на эти вопросы зависит только от (леджер, из, в), не от операции и даты (≈ 0.11 мс на операцию).
-- Стало: разбор маршрута без даты вынесен в rate_route; v_operation_eq зовёт его отдельным боковым соединением
-- (параметры только леджер/из/в — планировщик кэширует результат узлом Memoize), а курс на дату считают
-- rate_direct и новая rate_by_route. rate_fallback остался тонкой обёрткой над ними (для rate_on и прочих
-- потребителей), контракт rate_on / rate_fallback и приоритеты те же; схема данных не меняется.
-- Результат сверен со старой rate_fallback на случайных данных (см. openspec change rate-route-once).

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

-- Маршрут и кросс через USD для пары (from, to) — только когда прямого курса
-- нет. Зовётся из rate_on, напрямую потребителями не используется. Тонкая обёртка:
-- разбор маршрута без даты — rate_route, курс на дату — rate_by_route (wallet-api#51);
-- v_operation_eq зовёт их по отдельности, чтобы маршрут считался один раз на тройку
-- (леджер, из, в), а не на операцию.
--
-- Порядок:
--   0) есть ЛЮБОЙ живой прямой курс (на любую дату) — маршрута нет вовсе, даже
--      если все прямые курсы позже даты: прямой всегда приоритетнее;
--   1) явный маршрут леджера: цепочка шагов без разрывов (номера подряд с 1,
--      шаги стыкуются, концы = from/to; пары и валюты шагов живы). Курс =
--      произведение курсов шагов, каждый шаг — последний курс не позже даты
--      независимо от других; нет курса у какого-либо шага — курса нет. Такой
--      маршрут БЛОКИРУЕТ USD: молчаливая подмена исказила бы намерение;
--   2) кросс через USD: from -> USD -> to по двум прямым курсам. USD — валюта с
--      iso_code = 'USD', видимая леджеру (своя перекрывает общую); для самой USD
--      кросса нет.
-- rate_date — наибольшая из дат использованных курсов (дата, на которую
-- составной курс последний раз менялся).
CREATE OR REPLACE FUNCTION rate_fallback(p_ledger uuid, p_from uuid, p_to uuid, p_date date)
RETURNS TABLE (rate_date date, rate numeric)
LANGUAGE sql
STABLE
AS $$
    SELECT b.rate_date, b.rate
      FROM rate_route(p_ledger, p_from, p_to) k
     CROSS JOIN LATERAL rate_by_route(p_ledger, p_from, p_to, p_date, k.kind, k.usd, k.pairs, k.revs, k.flip) b
$$;

-- v_operation плюс курс на дату операции и сумма в эквиваленте — по строке на
-- каждую валюту эквивалента. Порт v_operation_eq из android-wallet/schema/view/.
--
-- Клиент реализует «курс на дату» через max(date) с группировкой по всем полям
-- операции и последующим джойном обратно за самим курсом. Здесь то же самое
-- выражено боковым соединением с LIMIT 1: смысл идентичен, но группировки по
-- дюжине колонок нет, а сортировка ложится на индекс
-- ix_currency_pair_rate_lookup (currency_pair_uuid, date DESC).
--
-- Порядок в LATERAL задаёт два правила разом:
--   date DESC          — последний курс не позже даты операции;
--   ledger_id IS NULL  — при равной дате ручной курс леджера бьёт общий
--                        (false сортируется раньше true).
--
-- Отсутствие COALESCE на курсе — принципиально, как и в клиенте. Если подставить
-- сюда 1, строка без курса перестанет быть NULL, кошелёк без курса молча войдёт в
-- итоги по курсу 1:1 и завысит их. NULL здесь означает «пересчитать нельзя», и
-- отчёт обязан пометить такую сумму как неполную (см. три состояния эквивалента
-- в android-wallet/docs/ARCHITECTURE.md).
--
-- Округление идёт по precision валюты эквивалента, а не по зашитой двойке, как в
-- клиенте: колонка для этого заведена, и захардкоженные два знака врали бы для
-- валюты с другой точностью.
--
-- Валюты эквивалента берутся видимые леджеру: общие плюс его собственные.
--
-- Курс = rate_on, но разобранный на две части (wallet-api#51): rate_route (как считать
-- курс без прямого — явный маршрут, кросс через USD или никак) зависит только от
-- (леджер, валюта операции, валюта эквивалента) и не принимает дату, поэтому стоит
-- отдельным боковым соединением и кэшируется узлом Memoize — один раз на тройку в
-- пределах запроса, а не на операцию (OFFSET 0 — не «лишнее»: он держит подзапрос
-- отдельным узлом, и Memoize над голой функцией планировщик не строит); на дату считают rate_direct и rate_by_route.
-- Приоритеты те же, что у rate_on: прямой курс (kind = 0), затем маршрут/USD (kind = 1, 2);
-- нет строки rate_route — курса нет, на дату не считаем ничего.
CREATE OR REPLACE VIEW v_operation_eq AS
SELECT o.ledger_id,
       o.uuid,
       o."date",
       o.acc_fr_uuid,
       o.acc_to_uuid,
       o.amount,
       o.comment,
       o.acc_fr_name,
       o.acc_to_name,
       o.acc_from_is_operating,
       o.acc_to_is_operating,
       o.currency_uuid,
       tc.uuid                                   AS to_currency_uuid,
       r."date"                                  AS max_date_rate,
       r.rate,
       round(r.rate * o.amount, tc."precision")  AS amount_eq
  FROM v_operation o
  CROSS JOIN LATERAL (
        SELECT c.uuid, c."precision"
          FROM currency c
         WHERE c.deleted_at IS NULL
           AND (c.ledger_id IS NULL OR c.ledger_id = o.ledger_id)
       ) tc
  LEFT JOIN LATERAL (SELECT rt.kind, rt.usd, rt.pairs, rt.revs, rt.flip
                       FROM rate_route(o.ledger_id, o.currency_uuid, tc.uuid) rt
                     OFFSET 0) k ON true
  LEFT JOIN LATERAL (
        SELECT rr."date", rr.rate
          FROM (SELECT d."date", d.rate
                  FROM rate_direct(o.ledger_id, o.currency_uuid, tc.uuid, o."date"::date) d
                 WHERE k.kind = 0
                UNION ALL
                SELECT b.rate_date, b.rate
                  FROM rate_by_route(o.ledger_id, o.currency_uuid, tc.uuid, o."date"::date,
                                     k.kind, k.usd, k.pairs, k.revs, k.flip) b
                 WHERE k.kind IS NOT NULL
                LIMIT 1) rr
       ) r ON true;
