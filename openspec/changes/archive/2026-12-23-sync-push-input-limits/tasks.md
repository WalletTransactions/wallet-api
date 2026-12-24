# Tasks

## 1. Предел вложенности тела
- [x] 1.1 `src/json_limits.hpp`: `within_depth(text, max)` + `kMaxJsonDepth = 64`; вызов в `authenticate_and_provision` (`src/sync.cpp`) до `json::parse`, `400` при превышении — и на push, и на pull
- [x] 1.2 Юнит-тест `tests/test_json_limits.cpp` (глубина на пределе/сверх, скобки внутри строк, экранированная кавычка) + HTTP-тест в `tests/test_sync.cpp` (слишком вложенный push → `400` до провижининга); файл добавить в `tests/CMakeLists.txt`

## 2. Предел длины Decimal-строки
- [x] 2.1 `is_decimal_string` (`src/sync_repo.cpp`): отвергать длину > 64 символов до `std::regex`
- [x] 2.2 Юнит-тест в `tests/test_sync_repo.cpp`: `build_upsert` на `operation_template_step` с многотысячезначным `amount_value` → `InvalidRow`; обычная сумма проходит

## 3. Документация и сборка
- [x] 3.1 `openapi.yaml` и `README.md`: отметить пределы вложенности и длины суммы у `/sync/push`
- [x] 3.2 Сборка wallet-api и `ctest` зелёные (CI debian:bookworm-slim, run 51441781715: Unit tests success)

## 4. Выкатка и проверка
- [x] 4.1 rc-тег на конец линии, дождаться строки `ok` в history test (`project_test_release_flow`) — `v1.2.5-rc.1`, history `ok` 2026-12-23T21:50
- [x] 4.2 На test: слишком вложенный и слишком длинный push → `400`, сервис жив; обычный синк по-прежнему работает — проверено (`400` оба, `/healthz` `200` после)
- [x] 4.3 `openspec validate sync-push-input-limits --strict`
- [x] 4.4 Архивировать change после проверки на test
