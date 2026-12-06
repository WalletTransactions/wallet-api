# Tasks

## 1. Роль в ответе загрузки

- [x] 1.1 `src/sync.cpp`: `ledger_out["role"] = ctx->role`. Проверка: интеграционный тест `reader_of_shared_ledger_cannot_write_via_rest_or_push` — читатель получает `reader`, владелец `owner`
- [x] 1.2 `openapi.yaml` (поле `role`, в `required`), `README.md` (пример ответа и пояснение). Проверка: YAML разбирается, пример в README совпадает с кодом
- [x] 1.3 Весь набор интеграционных тестов на чистом Postgres 16 с миграциями. Проверка: 261 тест, 0 упавших

## 2. Выкат

- [x] 2.1 PR #66 с автомержем, тег v1.2.0-rc.1, выкат на test. Проверка: pull под владельцем на test (вход platform android) вернул `"role":"owner"`; читатель покрыт интеграционным тестом, на устройстве — в приёмке android-wallet
- [x] 2.2 Архивировать change после проверки на test (`/opsx:archive`)
