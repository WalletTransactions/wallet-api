-- Откат rate-route-once: прежние rate_fallback (plpgsql, миграция 000046) и v_operation_eq; rate_route и rate_by_route удаляются.

-- Маршрут и кросс через USD для пары (from, to) — только когда прямого курса
-- нет. Зовётся из rate_on, напрямую потребителями не используется.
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
LANGUAGE plpgsql
STABLE
AS $$
DECLARE
    v_usd     uuid;
    v_n       int;
    v_rf      uuid;
    v_rt      uuid;
    v_prod    numeric;
    v_max     date;
    v_cnt     int;
    v_ok      boolean;
    v_at      uuid;
    v_ad      date;
    v_ar      numeric;
    v_bd      date;
    v_br      numeric;
    s         record;
    x         record;
BEGIN
    -- 0. прямой курс есть (хоть на какую-то дату) — маршрут не применяется
    -- Прямая или обратная пара с живым курсом на любую дату, либо тождественный курс валюты. Те же условия,
    -- что в rate_direct, но без выбора «лучшего» курса и без развёртки вьюхи v_currency_conversion — только
    -- факт существования, по индексу ix_currency_pair_rate_lookup (раньше читалась вся вьюха курсов, wallet-api#51).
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
        v_at := v_rf; v_ok := true; v_prod := 1; v_max := DATE '2000-01-01'; v_cnt := 0;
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
            SELECT r."date" AS d, CASE WHEN s.is_reverse THEN 1.0 / r.rate ELSE r.rate END AS step_rate
              INTO x
              FROM currency_pair_rate r
             WHERE r.currency_pair_uuid = s.currency_pair_uuid AND r.deleted_at IS NULL
               AND (r.ledger_id IS NULL OR r.ledger_id = p_ledger) AND r."date" <= p_date
             ORDER BY r."date" DESC, (r.ledger_id IS NULL)
             LIMIT 1;
            IF NOT FOUND THEN
                v_prod := NULL;
            ELSIF v_prod IS NOT NULL THEN
                v_prod := v_prod * x.step_rate;
                v_max := greatest(v_max, x.d);
            END IF;
        END LOOP;
        IF v_ok AND v_cnt = v_n AND v_at = v_rt THEN
            -- структурно валидный маршрут: курс по нему либо есть, либо нет — USD не подставляется
            IF v_prod IS NOT NULL THEN
                rate_date := v_max;
                rate := CASE WHEN v_rf = p_from THEN v_prod ELSE 1.0 / v_prod END;
                RETURN NEXT;
            END IF;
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

    -- Плечи по очереди: нет первого — второе не считаем (оба нужны, иначе курса нет).
    SELECT d."date", d.rate INTO v_ad, v_ar FROM rate_direct(p_ledger, p_from, v_usd, p_date) d;
    IF NOT FOUND THEN RETURN; END IF;
    SELECT d."date", d.rate INTO v_bd, v_br FROM rate_direct(p_ledger, v_usd, p_to, p_date) d;
    IF NOT FOUND THEN RETURN; END IF;
    rate_date := greatest(v_ad, v_bd);
    rate := v_ar * v_br;
    RETURN NEXT;
END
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
  LEFT JOIN LATERAL (
        SELECT rr."date", rr.rate
          FROM rate_on(o.ledger_id, o.currency_uuid, tc.uuid, o."date"::date) rr
       ) r ON true;

DROP FUNCTION rate_by_route(uuid, uuid, uuid, date, smallint, uuid, uuid[], boolean[], boolean);
DROP FUNCTION rate_route(uuid, uuid, uuid);
