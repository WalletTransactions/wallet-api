# Пределы /sync: limit у pull и квота загрузок

Задача: [wallet-api#81](https://github.com/WalletTransactions/wallet-api/issues/81) (low).

## Why

`GET /sync/pull?limit=` не проверялся: отрицательный давал ошибку Postgres и
`500`, огромный — весь леджер одним ответом. `POST /sync/blobs` принимал любое
число файлов: один пользователь мог заполнить диск базы.

## What Changes

- `limit` приводится к 1..1000.
- Квота на пользователя: 500 новых содержимых и 100 МиБ за сутки, сверх — `429`.

## Capabilities

### Modified Capabilities

- `sync-pull` — границы `limit`.
- `icon-blobs` — суточная квота загрузок.

## Impact

- `src/sync.{hpp,cpp}`, `src/blob.cpp`, `src/blob_quota.hpp` (новый),
  `openapi.yaml`, `README.md`, VERSION 1.2.9.
- Android просит `limit=500`. На `429` он пишет отказ в журнал, иконка остаётся
  своей и уйдёт следующим синком; менять клиент не нужно.
