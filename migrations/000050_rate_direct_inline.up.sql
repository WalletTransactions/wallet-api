-- Change rate-direct-inline (wallet-api#74, продолжение #71/#72): v_operation_eq считает прямой курс не-тождественных
-- валют встроенным запросом по currency_pair / currency_pair_rate, без вызова rate_direct на каждую операцию.
-- Результат 1:1 (правила rate_direct сохранены, см. комментарий к представлению). Данные и контракт API не меняются.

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
--
-- Валюта операции = валюта эквивалента: курс тождественный, (2000-01-01, 1) — ровно то, что
-- возвращает тождественная ветка rate_direct, но без вызова функции: она читает
-- v_currency_conversion на каждую операцию (≈ 1.5 мс на Raspberry Pi 1, wallet-api#71).
-- Первая ветка UNION ALL: LIMIT 1 останавливается на ней, остальные не выполняются.
--
-- Прямой курс (kind = 0) считается здесь же, без вызова rate_direct (wallet-api#74): функция читает
-- v_currency_conversion на каждую операцию (≈ 2.4 мс на Raspberry Pi 1 на 1399 операций в других валютах).
-- Правила те же, что у rate_direct без тождественной ветки (она выше): прямая пара (из, в) и обратная (в, из) живые
-- и видимые леджеру; по каждой ОДИН последний курс не позже даты по индексу ix_currency_pair_rate_lookup
-- (LATERAL … LIMIT 1), затем лучший: дата DESC, при равной дате курс леджера поверх общего; у обратной пары 1/rate;
-- удалённые пары, курсы и валюта операции не берутся. Курс виден леджеру, если он общий или леджера (пары выше
-- уже отфильтрованы по леджеру, поэтому прежние два условия rate_direct сводятся к одному). Сами пары зависят только от (леджер, из, в), поэтому
-- ищутся отдельным боковым соединением dp (OFFSET 0 — как у rate_route: Memoize считает его один раз на тройку,
-- а не на операцию); на операцию остаётся один заход по индексу курсов на найденную пару.
-- rate_direct остаётся для rate_by_route и rate_route.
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
  LEFT JOIN LATERAL (SELECT array_agg(q.uuid) AS pairs, array_agg(q.ledger_id) AS pair_ledgers,
                            array_agg(q.is_reverse) AS revs
                       FROM (SELECT cp.uuid, cp.ledger_id, false AS is_reverse
                               FROM currency_pair cp
                              WHERE cp.base_currency_uuid = o.currency_uuid
                                AND cp.quote_currency_uuid = tc.uuid
                                AND cp.deleted_at IS NULL
                                AND (cp.ledger_id IS NULL OR cp.ledger_id = o.ledger_id)
                             UNION ALL
                             SELECT cp.uuid, cp.ledger_id, true
                               FROM currency_pair cp
                              WHERE cp.base_currency_uuid = tc.uuid
                                AND cp.quote_currency_uuid = o.currency_uuid
                                AND cp.deleted_at IS NULL
                                AND (cp.ledger_id IS NULL OR cp.ledger_id = o.ledger_id)) q
                      WHERE EXISTS (SELECT 1 FROM currency c
                                     WHERE c.uuid = o.currency_uuid AND c.deleted_at IS NULL)
                     OFFSET 0) dp ON true
  LEFT JOIN LATERAL (
        SELECT rr."date", rr.rate
          FROM (SELECT DATE '2000-01-01' AS "date", 1::numeric AS rate
                 WHERE o.currency_uuid = tc.uuid
                UNION ALL
                SELECT d."date", d.rate
                  FROM (SELECT r.d AS "date",
                               CASE WHEN p.is_reverse THEN 1.0 / r.rate ELSE r.rate END AS rate
                          FROM unnest(dp.pairs, dp.pair_ledgers, dp.revs) AS p(uuid, ledger_id, is_reverse)
                         CROSS JOIN LATERAL (
                                SELECT rr."date" AS d, rr.rate,
                                       (COALESCE(rr.ledger_id, p.ledger_id) IS NULL) AS is_ref
                                  FROM currency_pair_rate rr
                                 WHERE rr.currency_pair_uuid = p.uuid
                                   AND rr.deleted_at IS NULL
                                   AND (rr.ledger_id IS NULL OR rr.ledger_id = o.ledger_id)
                                   AND rr."date" <= o."date"::date
                                 ORDER BY rr."date" DESC, (COALESCE(rr.ledger_id, p.ledger_id) IS NULL)
                                 LIMIT 1) r
                         ORDER BY r.d DESC, r.is_ref
                         LIMIT 1) d
                 WHERE k.kind = 0
                UNION ALL
                SELECT b.rate_date, b.rate
                  FROM rate_by_route(o.ledger_id, o.currency_uuid, tc.uuid, o."date"::date,
                                     k.kind, k.usd, k.pairs, k.revs, k.flip) b
                 WHERE k.kind IS NOT NULL
                LIMIT 1) rr
       ) r ON true;
