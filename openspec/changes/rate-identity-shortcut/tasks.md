# Tasks

## 1. SQL

- [x] 1.1 `v_operation_eq`: тождественная ветка первой в `UNION ALL`. Проверка: md5 всех строк (EUR+USD) до/после — 0 расхождений (test 17 662 строки, Pi 17 768)
- [x] 1.2 Миграция `000049_rate_identity_shortcut` (up/down), `schema/view/v_operation_eq.sql`, VERSION 1.2.2. Проверка: up→down→up на чистой базе

## 2. Замер и тесты

- [x] 2.1 Замер (прототип, откат): test x86 `f_expanse_for_period` 2,47 → 0,98 с, Pi 1 26,9 → 9,9 с
- [ ] 2.2 Интеграционные тесты wallet-api и wallet-report на чистом Postgres 16 с миграциями до 000049

## 3. Выкат

- [ ] 3.1 PR, тег v1.2.2-rc.1, выкат на test, замер на test после выката
- [ ] 3.2 Change архивирован
