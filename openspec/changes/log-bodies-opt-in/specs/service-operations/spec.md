## MODIFIED Requirements

### Requirement: Обязательная конфигурация
Сервис SHALL требовать `AUTH_SERVICE_URL` и `DATABASE_URL`. Без них —
ошибка в лог и выход с кодом 1. Необязательные: `HOST` (`127.0.0.1`), `PORT`
(`8082`), `DATABASE_POOL_SIZE` (`8`, < 1 — выход с кодом 1), `LOG_DIR`,
`LOG_LEVEL` (по умолчанию `info`), `LOG_BODIES`, `LOG_SQL_PARAMS`, `LOG_SQL_MASK_PARAMS`.
Переменные читаются и из `.env`.

#### Scenario: Нет DATABASE_URL
- **WHEN** сервис запущен без `DATABASE_URL`
- **THEN** в логе ошибка с подсказкой, процесс завершается с кодом 1

#### Scenario: Пул нулевого размера
- **WHEN** `DATABASE_POOL_SIZE=0`
- **THEN** процесс завершается с кодом 1

### Requirement: Структурные логи
Сервис SHALL писать JSON-строки (`ts` в UTC, `level`, `service`,
`trace_id`, `msg`) в stdout или в дневные файлы `LOG_DIR`. Каждый запрос —
строка `event` = `request_finished` с `duration_ms` и `user_id`. Отдельная debug-строка
`request_body` несёт размеры тел запроса и ответа; сами тела (до 1024 байт) —
только при `LOG_BODIES=1`. Тела `/api/ledger/invites*` и `/api/invites/*` не
пишутся никогда. Каждый SQL — debug-строка
`db_query` с `duration_ms` и `rows`, сбой SQL — error.

#### Scenario: Большое тело запроса
- **WHEN** при `LOG_BODIES=1` загружается blob размером 500 КиБ
- **THEN** debug-строка содержит первые 1024 байта тела и пометку об обрезке с полным размером

#### Scenario: Debug без LOG_BODIES
- **WHEN** `LOG_LEVEL=debug`, `LOG_BODIES` не задан, приходит `POST /sync/push`
- **THEN** в debug-строке есть `request_bytes` и `response_bytes`, содержимого тел нет

#### Scenario: Приглашение при включённых телах
- **WHEN** `LOG_BODIES=1` и создаётся приглашение `POST /api/ledger/invites`
- **THEN** токена приглашения в журнале нет, записаны только размеры
