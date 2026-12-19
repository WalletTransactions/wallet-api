## Why

[wallet-api#74](https://github.com/WalletTransactions/wallet-api/issues/74), продолжение #71/#72: после тождественной ветки на Raspberry Pi 1 B (копия prod, 8884 операции) тяжёлый отчёт идёт ~10 с. Остаток — `rate_direct` на каждую операцию в валюте, отличной от валюты эквивалента (1399 операций, ≈ 2,4 мс на вызов: SQL-функция читает `v_currency_conversion` с `UNION ALL` и двумя `JOIN currency` на каждую строку).

## What Changes

- `v_operation_eq`: ветка прямого курса (`kind = 0`) считается встроенным запросом, без вызова `rate_direct`. Правила `rate_direct` те же: прямая пара (из, в) и обратная (в, из), живые и видимые леджеру; по каждой — один последний курс не позже даты по `ix_currency_pair_rate_lookup`; лучший: дата DESC, при равной дате курс леджера поверх общего; у обратной пары `1/rate`; удалённые пары, курсы и валюта операции не берутся.
- Сами пары зависят только от `(леджер, из, в)`, поэтому ищутся отдельным боковым соединением `dp` (`OFFSET 0`, как у `rate_route`): Memoize считает его один раз на тройку, на операцию остаётся заход по индексу курсов.
- Миграция `000050_rate_direct_inline` (up/down), VERSION 1.2.3. `rate_direct` остаётся (его зовут `rate_by_route` и `rate_route`). Данные и контракт API не меняются.

## Capabilities

### Modified Capabilities
- `currency-route-rates`: требование «Прямой курс без вызова rate_direct» (результат не меняется).

## Impact

- `wallet-api`: `schema/view/v_operation_eq.sql`, `migrations/000050_*`.
- Отчёты wallet-report и экраны — без изменений кода, быстрее.
- Замер (прототип в транзакции с откатом, копия prod на Pi 1): `f_expanse_for_period` 10,0–10,7 → 6,4–6,9 с; md5 результата и всех 195 448 строк `v_operation_eq` — 0 расхождений.
