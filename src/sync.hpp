// POST /sync/push и GET /sync/pull (org/docs/TODO_mobile_sync.md, Фаза 2) —
// синхронизация локальной SQLite Android-клиента с этим сервисом; push
// заодно — запись операций из бота и веба. Нужен токен с claim'ом device_id
// (мобильный вход, бот, браузер — см. README google-auth); без него — 403
// device_required, см. authenticate_and_provision в sync.cpp.
#pragma once

#include <cstdint>

#include "app_state.hpp"
#include "httplib.h"

namespace syncapi {

// Размер страницы pull из параметра limit: 1..1000 (wallet-api#81). Иначе
// отрицательный давал ошибку Postgres и 500, а огромный — весь леджер одним
// ответом.
inline constexpr int64_t kMaxPullLimit = 1000;
inline int clamp_pull_limit(int64_t requested) {
    if (requested < 1) return 1;
    return static_cast<int>(requested > kMaxPullLimit ? kMaxPullLimit : requested);
}

void register_routes(httplib::Server& svr, AppState& state);

} // namespace syncapi
