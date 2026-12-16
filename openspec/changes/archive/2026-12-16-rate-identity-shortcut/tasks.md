# Tasks

## 1. SQL

- [x] 1.1 `v_operation_eq`: тождественная ветка первой в `UNION ALL`. Проверка: md5 всех строк (EUR+USD) до/после — 0 расхождений (test 17 662 строки, Pi 17 768)
- [x] 1.2 Миграция `000049_rate_identity_shortcut` (up/down), `schema/view/v_operation_eq.sql`, VERSION 1.2.2. Проверка: up→down→up на чистой базе

## 2. Замер и тесты

- [x] 2.1 Замер (прототип, откат): test x86 `f_expanse_for_period` 2,47 → 0,98 с, Pi 1 26,9 → 9,9 с
- [x] 2.2 CI PR #72 (тесты wallet-api) и CI main — зелёные; миграции 1–49 и up→down→up для 049 — на чистом Postgres 16

## 3. Выкат

- [x] 3.1 PR #72, тег v1.2.2-rc.2 на смёрженном коммите, выкат на test (`/version` 1.2.2, миграция 49), замер на test: `f_expanse_for_period` 2,47 → 1,01 с, md5 строк прежний; Pi 1: 26,9 → 10,2 с
- [x] 3.2 Change архивирован
