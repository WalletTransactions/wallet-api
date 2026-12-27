// Захват аккаунта через Google (google-auth#37). Кто угодно мог завести аккаунт на
// чужую почту по паролю, раздать доступ к его леджеру и ждать владельца. Когда
// владелец входит через Google, google-auth кладёт в его токены claim
// `claimed_at` (unix-секунды), а здесь первый же запрос с ним снимает весь
// розданный раньше доступ — до хендлера, то есть до первой записи владельца.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include "db.hpp"
#include "httplib.h"
#include "util/jwks.hpp"

namespace claim_reset {

// Одной транзакцией: чужие участники и активные приглашения леджера, которым
// владеет user_id, снимаются; из леджеров, где он не владелец, он выходит
// (прежний хозяин аккаунта мог передать владение себе). Данные не удаляются.
// false — этот захват уже обработан.
bool apply(db::Database& db, const std::string& user_id, int64_t claimed_at);

// Токен выпущен до захвата, который здесь уже обработан: подпись и exp у него
// ещё верны (до 15 минут), но раздавать доступ с ним нельзя.
bool is_stale(db::Database& db, const std::string& user_id, int64_t token_claimed_at);

// Обработанные захваты в памяти — чтобы не ходить в базу на каждый запрос.
class Seen {
public:
    bool has(const std::string& user_id, int64_t claimed_at);
    void add(const std::string& user_id, int64_t claimed_at);

private:
    std::mutex mutex_;
    std::unordered_map<std::string, int64_t> done_;
};

// После authz::gate, до хендлеров. Старый токен на /api/ledger/* и
// /api/invites/* (кроме чтения) получает 401 — клиент обновит его и повторит.
httplib::Server::HandlerResponse gate(const httplib::Request& req, httplib::Response& res, jwks::Cache& jwks,
                                      db::Pool& pool, Seen& seen);

} // namespace claim_reset
