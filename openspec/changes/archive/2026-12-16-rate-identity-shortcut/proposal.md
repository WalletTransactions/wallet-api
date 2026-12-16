## Why

[wallet-api#71](https://github.com/WalletTransactions/wallet-api/issues/71): копия prod (8884 операции, 2019–2026) на Raspberry Pi 1 B считает тяжёлые отчёты 27 с. После #51 маршрут кэшируется, но `rate_direct` по-прежнему вызывается на **каждую** операцию (≈ 1,5 мс на Pi), в том числе когда валюта операции совпадает с валютой эквивалента (у владельца 84% операций) и курс тождественный.

## What Changes

- `v_operation_eq`: первая ветка бокового соединения курса — тождественный курс `(2000-01-01, 1)` при `валюта операции = валюта эквивалента`, без вызова `rate_direct`. Это ровно то, что возвращала тождественная ветка `rate_direct`, поэтому `max_date_rate`, `rate`, `amount_eq` не меняются.
- Миграция `000049_rate_identity_shortcut` (up/down), VERSION 1.2.2. Данные и контракт API не меняются.

## Capabilities

### Modified Capabilities
- `currency-route-rates`: требование «Тождественный курс без вызова функций курса» (результат не меняется).

## Impact

- `wallet-api`: `schema/view/v_operation_eq.sql`, `migrations/000049_*`.
- Отчёты wallet-report и экраны — без изменений кода, быстрее. Замер (прототип, откат): Pi 1 `f_expanse_for_period` 26,9 → 9,9 с, test (x86) 2,47 → 0,98 с; 0 расхождений по md5 всех строк.
