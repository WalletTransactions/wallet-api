## Why

Клиент (android-wallet) не знает роль участника в леджере. Читатель (`reader`) получает `403 reader_cannot_write` на push (change `reader-write-guard`), а ошибка push останавливает pull: данные владельца перестают приходить. Чтобы клиент прятал запись и не слал читателю push, роль должна приходить в ответе загрузки — без лишнего запроса и без чужих email.

## What Changes

- `GET /sync/pull`: в блок `ledger` добавляется поле `role` — роль вызывающего в этом леджере (`owner`, `member`, `reader`), в каждом ответе.
- `openapi.yaml`, `README.md` — описание поля.
- Интеграционный тест: читатель и владелец получают каждый свою роль.

## Capabilities

### New Capabilities

Нет.

### Modified Capabilities

- `sync-pull` — новое требование «Роль вызывающего в ответе».

## Impact

- Код: `src/sync.cpp` (одна строка), `openapi.yaml`, `README.md`, `tests_integration/test_currency_routes_api.cpp`.
- Совместимость: поле добавляется, остальное не меняется; клиенты без знания поля работают как раньше. Схема БД не меняется.
- Клиенты: android-wallet читает поле (change `reader-read-only-mode`); wallet-telegram и веб не затронуты.
- Выкат: rc-тег, test; prod — по обычному порядку релизов.
