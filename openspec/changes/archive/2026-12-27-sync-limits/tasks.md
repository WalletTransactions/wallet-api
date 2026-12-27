# Tasks

## 1. Работа
- [x] 1.1 `limit` у pull: 1..1000
- [x] 1.2 Квота `POST /sync/blobs`, `429` с `Retry-After`
- [x] 1.3 Юнит-тесты `tests/test_sync_limits.cpp`; openapi, README

## 2. Выкатка
- [x] 2.1 rc `v1.2.9-rc.1`; на test: `limit=-5` и `limit=4294967295` — `200`, загрузка и повтор blob — `200`
