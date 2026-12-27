#include "claim_reset.hpp"

#include "nlohmann/json.hpp"
#include "session.hpp"
#include "util/log.hpp"

namespace claim_reset {

namespace {

bool changes_access(const httplib::Request& req) {
    if (req.method == "GET" || req.method == "HEAD") return false;
    return req.path.rfind("/api/ledger/", 0) == 0 || req.path.rfind("/api/invites/", 0) == 0;
}

} // namespace

bool apply(db::Database& db, const std::string& user_id, int64_t claimed_at) {
    auto tx = db.begin_transaction();
    // Отметка первой: параллельный запрос ждёт на этой строке и после коммита
    // увидит, что захват уже обработан.
    auto marked = tx.exec(
        "INSERT INTO app_user (id, claimed_at) VALUES ($1, to_timestamp($2::bigint)) "
        "ON CONFLICT (id) DO UPDATE SET claimed_at = EXCLUDED.claimed_at "
        "WHERE app_user.claimed_at IS NULL OR app_user.claimed_at < EXCLUDED.claimed_at "
        "RETURNING id",
        {user_id, std::to_string(claimed_at)});
    if (marked.rows.empty()) return false;

    auto removed = tx.exec(
        "DELETE FROM ledger_member WHERE user_id <> $1 AND ledger_id IN "
        "(SELECT ledger_id FROM ledger_member WHERE user_id = $1 AND role = 'owner') RETURNING user_id",
        {user_id});
    auto revoked = tx.exec(
        "UPDATE ledger_invite SET revoked_at = now() WHERE used_at IS NULL AND revoked_at IS NULL AND ledger_id IN "
        "(SELECT ledger_id FROM ledger_member WHERE user_id = $1 AND role = 'owner') RETURNING id",
        {user_id});
    auto left = tx.exec("DELETE FROM ledger_member WHERE user_id = $1 AND role <> 'owner' RETURNING ledger_id",
                        {user_id});
    tx.commit();
    applog::warn("account claimed by google: ledger access reset",
                 {{"event", "claim_reset"},
                  {"members_removed", removed.rows.size()},
                  {"invites_revoked", revoked.rows.size()},
                  {"ledgers_left", left.rows.size()}});
    return true;
}

bool is_stale(db::Database& db, const std::string& user_id, int64_t token_claimed_at) {
    return !db.exec("SELECT 1 FROM app_user WHERE id = $1 AND claimed_at > to_timestamp($2::bigint)",
                    {user_id, std::to_string(token_claimed_at)})
                .rows.empty();
}

bool Seen::has(const std::string& user_id, int64_t claimed_at) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = done_.find(user_id);
    return it != done_.end() && it->second >= claimed_at;
}

void Seen::add(const std::string& user_id, int64_t claimed_at) {
    std::lock_guard<std::mutex> lock(mutex_);
    done_[user_id] = claimed_at;
}

httplib::Server::HandlerResponse gate(const httplib::Request& req, httplib::Response& res, jwks::Cache& jwks,
                                      db::Pool& pool, Seen& seen) {
    auto payload = session::verified_payload(req, jwks);
    if (!payload) return httplib::Server::HandlerResponse::Unhandled; // 401 ответит хендлер
    std::string user_id = payload->value("sub", std::string{});
    int64_t claimed_at = payload->value("claimed_at", int64_t{0});
    if (user_id.empty()) return httplib::Server::HandlerResponse::Unhandled;

    if (claimed_at > 0 && !seen.has(user_id, claimed_at)) {
        applog::set_user(user_id);
        apply(*pool.acquire(), user_id, claimed_at);
        seen.add(user_id, claimed_at);
    }
    if (changes_access(req) && is_stale(*pool.acquire(), user_id, claimed_at)) {
        applog::warn("token issued before account claim", {{"event", "claim_stale_token"}});
        res.status = 401;
        res.set_content(R"({"error":"unauthenticated"})", "application/json");
        return httplib::Server::HandlerResponse::Handled;
    }
    return httplib::Server::HandlerResponse::Unhandled;
}

} // namespace claim_reset
