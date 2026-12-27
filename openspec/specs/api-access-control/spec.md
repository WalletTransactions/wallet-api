# api-access-control Specification

## Purpose
Проверка того, кто обращается к wallet-api: сервис сам не логинит и не выдаёт
токены, а принимает только access-токены google-auth, адресованные ему, с
правом на конкретное действие.

## Requirements

### Requirement: Источник токена
Сервис SHALL брать access-токен из заголовка `Authorization: Bearer <токен>`,
а при его отсутствии — из cookie `session`. Если есть оба, используется
Bearer. Заголовок `Authorization` другой схемы игнорируется, и тогда
используется cookie.

#### Scenario: Мобильный клиент без cookie
- **WHEN** запрос несёт только `Authorization: Bearer` с действительным токеном
- **THEN** запрос аутентифицирован пользователем из claim'а `sub`

#### Scenario: Bearer и cookie одновременно
- **WHEN** запрос несёт и Bearer, и cookie `session` с токенами разных пользователей
- **THEN** запрос аутентифицирован пользователем из Bearer-токена

### Requirement: Проверка подписи по JWKS
Сервис SHALL принимать только токены RS256 с верной подписью ключом из
`{AUTH_SERVICE_URL}/.well-known/jwks.json` по `kid` и с неистёкшим `exp`.
Ключи кешируются в памяти. При неизвестном `kid` JWKS запрашивается
повторно. Общих секретов с google-auth нет.

#### Scenario: Неизвестный kid
- **WHEN** токен подписан ключом, `kid` которого нет в JWKS даже после повторного запроса
- **THEN** запрос не аутентифицирован

#### Scenario: Просроченный токен
- **WHEN** у токена с верной подписью истёк `exp`
- **THEN** запрос не аутентифицирован

### Requirement: Ответ без аутентификации
Эндпоинт API, получивший запрос без токена или с токеном, не прошедшим
проверку подписи и срока, SHALL отвечать `401` с телом
`{"error":"unauthenticated"}`. Причина (нет токена, битая подпись, истёк)
в ответе не различается.

#### Scenario: Запрос без токена
- **WHEN** `GET /api/ledger/members` приходит без Bearer и без cookie
- **THEN** ответ `401`, `error` = `unauthenticated`

### Requirement: Адресат и издатель токена
Для путей API с требуемым scope сервис SHALL до хендлера проверить у токена
с верной подписью: `aud` есть и содержит `wallet-api` (строкой или в
массиве), а `iss` = `google-auth`. Иначе ответ `401` с заголовком
`WWW-Authenticate: Bearer error="invalid_token", …`.

#### Scenario: Токен старого формата
- **WHEN** токен с верной подписью не несёт `aud`
- **THEN** ответ `401`, `error` = «токен старого формата — войдите заново»

#### Scenario: Токен для другого сервиса
- **WHEN** `aud` токена = `wallet-report`
- **THEN** ответ `401`, `error` = «токен выпущен не для wallet-api»

### Requirement: Scope по пути и методу
Сервис SHALL требовать scope по пути: `DELETE /api/account` — `account`;
`POST /sync/push` — `wallet:write` или `expense:write`; `GET /sync/pull` —
`wallet:read`; `/sync/blobs*`, `/api/ledger/*`, `/api/invites/*`,
`/api/currency-pairs*`, `/api/currencies*` — `wallet:read` для GET/HEAD и
`wallet:write` для прочих методов; `/api/admin/icons*` — `wallet:write` для всех методов.
Scope сравнивается целым словом.

#### Scenario: Нет нужного scope
- **WHEN** токен со scope `wallet:read` отправляет `POST /api/ledger/invites`
- **THEN** ответ `403`, `WWW-Authenticate: Bearer error="insufficient_scope", …`, `error` = «нужен scope wallet:write»

#### Scenario: Токен бота на push
- **WHEN** токен со scope `expense:write` без `wallet:write` отправляет `POST /sync/push`
- **THEN** проверка scope пройдена, дальше действуют ограничения режима «только новые операции» (`sync-push`)

#### Scenario: Похожий scope
- **WHEN** scope токена = `wallet:readonly`
- **THEN** для `GET /sync/pull` scope `wallet:read` считается отсутствующим

#### Scenario: Админская ручка иконок без wallet:write
- **WHEN** токен администратора со scope `wallet:read` отправляет `POST /api/admin/icons`
- **THEN** ответ `403` с `error` = «нужен scope wallet:write», проверка роли не выполняется

#### Scenario: Правка валюты без записи
- **WHEN** токен со scope `wallet:read` отправляет `PATCH /api/currencies/{uuid}`
- **THEN** ответ `403`, `error` = «нужен scope wallet:write»

### Requirement: Служебные пути без токена
`/healthz`, `/version`, `/metrics`, `/openapi.yaml`, `/docs` и
`/vendor/swagger-ui/*` SHALL отвечать без аутентификации и без проверки
scope.

#### Scenario: Проверка живости
- **WHEN** `GET /healthz` приходит без токена
- **THEN** ответ `200`

### Requirement: Учёт проверок токена
Каждую проверку `iss`/`aud`/`scope` сервис SHALL учитывать в метрике
`jwt_claims_total{result}` (`ok`, `legacy`, `wrong_issuer`,
`wrong_audience`, `insufficient_scope`), а каждый отказ записывать в лог
уровня warn с `event` = `jwt_rejected` и причиной.

#### Scenario: Отказ по scope в метрике
- **WHEN** запрос отклонён из-за недостающего scope
- **THEN** `jwt_claims_total{result="insufficient_scope"}` увеличивается на 1, в логе `reason` = `insufficient_scope` и `required_scope`

### Requirement: Запись только для владельца и участника
После проверки scope пишущие методы (`POST`, `PATCH`, `DELETE`)
`/api/currencies*`, `/api/currency-pairs*` и `/api/currency-routes*` SHALL
отвечать участнику с ролью `reader` `403` `{"error":"reader_cannot_write"}`
до любых изменений. Scope `wallet:write` роль не заменяет.

#### Scenario: Читатель правит валюту
- **WHEN** читатель с токеном `wallet:read wallet:write` вызывает `PATCH /api/currencies/{uuid}`
- **THEN** ответ `403`, `error` = `reader_cannot_write`, валюта не изменена

#### Scenario: Читатель смотрит маршруты
- **WHEN** читатель вызывает `GET /api/currency-routes`
- **THEN** ответ `200`

### Requirement: Предел тела запроса
Сервис SHALL принимать тело запроса не больше 8 МБ: запрос, прошедший
проверку токена, с телом больше — `413` без чтения тела (без токена — `401`,
тело тоже не читается).

#### Scenario: Слишком большое тело
- **WHEN** на `POST /sync/push` с действующим токеном приходит тело 9 МБ
- **THEN** ответ `413`, тело не разбирается

### Requirement: Неизвестный путь закрыт
Путь, для которого не задан ни scope, ни признак служебного (открытого без
токена), сервис SHALL отклонять до хендлеров ответом `404`
`{"error":"not_found"}` — с токеном и без него. Каждый зарегистрированный
маршрут SHALL относиться ровно к одной из двух групп; это проверяет юнит-тест
по исходникам.

#### Scenario: Маршрут забыли внести в таблицу scope
- **WHEN** хендлер зарегистрирован, а пути нет ни в таблице scope, ни среди служебных
- **THEN** юнит-тест падает с именем маршрута, а сервис отвечает на этот путь `404`, хендлер не вызывается

#### Scenario: Похожий на служебный путь
- **WHEN** приходит `GET /healthzx`
- **THEN** ответ `404` с `error` = `not_found`
