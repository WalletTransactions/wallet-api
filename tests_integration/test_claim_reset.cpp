// Захват аккаунта через Google (claim_reset.hpp, google-auth#37) на живом Postgres.
#include "claim_reset.hpp"

#include <chrono>
#include <memory>
#include <thread>

#include "../tests/test_rsa_helper.hpp"
#include "fixture.hpp"
#include "invites_repo.hpp"
#include "nlohmann/json.hpp"
#include "test_framework.hpp"
#include "util/uuid.hpp"

using invites_repo::AcceptStatus;
using invites_repo::find_membership;
using Handler = httplib::Server::HandlerResponse;

namespace {

constexpr int64_t kClaim = 1800000000;
constexpr const char* kKid = "it-claim-kid";

// Второй аккаунт злоумышленника принимает приглашение в леджер owner.
std::string join(db::Database& db, const fixture::TestIdentity& owner) {
    auto invite = invites_repo::create_invite(db, owner.ledger_id, owner.user_id, "member", 30);
    std::string id = uuidgen::v4();
    REQUIRE(invites_repo::accept_invite(db, id, "second@example.com", invite.token).status == AcceptStatus::kOk);
    return id;
}

} // namespace

TEST(claim_reset_drops_members_and_invites_once) {
    auto db = fixture::open();
    auto victim = fixture::make_identity(*db);
    auto bystander = fixture::make_identity(*db);
    std::string bystander_member = join(*db, bystander);
    std::string attacker = join(*db, victim);
    auto pending = invites_repo::create_invite(*db, victim.ledger_id, victim.user_id, "member", 30);

    CHECK(claim_reset::apply(*db, victim.user_id, kClaim));
    CHECK(!find_membership(*db, attacker).has_value());
    CHECK(invites_repo::accept_invite(*db, uuidgen::v4(), "third@example.com", pending.token).status ==
          AcceptStatus::kInvalidOrExpired);
    auto own = find_membership(*db, victim.user_id);
    REQUIRE(own.has_value());
    CHECK_EQ(own->ledger_id, victim.ledger_id); // леджер и данные остаются
    CHECK_EQ(own->role, std::string("owner"));
    CHECK(find_membership(*db, bystander_member).has_value()); // чужой леджер не тронут

    // Доступ, который владелец раздал сам, повторный запрос с тем же claim не снимает.
    std::string family = join(*db, victim);
    CHECK(!claim_reset::apply(*db, victim.user_id, kClaim));
    CHECK(find_membership(*db, family).has_value());
}

TEST(claim_reset_leaves_ledger_whose_ownership_was_transferred) {
    auto db = fixture::open();
    auto victim = fixture::make_identity(*db);
    std::string attacker = join(*db, victim);
    REQUIRE(invites_repo::transfer_owner(*db, victim.ledger_id, victim.user_id, attacker) ==
            invites_repo::TransferStatus::kOk);

    CHECK(claim_reset::apply(*db, victim.user_id, kClaim));
    CHECK(!find_membership(*db, victim.user_id).has_value()); // свой заведётся первым же синком
    CHECK_EQ(find_membership(*db, attacker)->role, std::string("owner"));
}

TEST(claim_reset_gate_applies_claim_and_rejects_old_token) {
    auto db = fixture::open();
    auto victim = fixture::make_identity(*db);
    std::string attacker = join(*db, victim);

    TestRsaKey key;
    std::string jwks_body = make_test_jwks(key, kKid);
    httplib::Server jwks_server;
    jwks_server.Get("/.well-known/jwks.json", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(jwks_body, "application/json");
    });
    int port = jwks_server.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { jwks_server.listen_after_bind(); });
    jwks::Cache jwks("http://127.0.0.1:" + std::to_string(port));
    db::Pool pool(fixture::database_url(), 2);
    claim_reset::Seen seen;

    auto call = [&](const char* method, const char* path, int64_t claimed_at) {
        auto exp = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()).count() + 900;
        nlohmann::json claims = {{"sub", victim.user_id}, {"exp", exp}};
        if (claimed_at > 0) claims["claimed_at"] = claimed_at;
        httplib::Request req;
        req.method = method;
        req.path = path;
        req.headers.emplace("Authorization", "Bearer " + make_test_jwt(key, kKid, claims));
        httplib::Response res;
        return claim_reset::gate(req, res, jwks, pool, seen);
    };

    CHECK(call("POST", "/api/ledger/invites", 0) == Handler::Unhandled); // захвата ещё не было
    CHECK(find_membership(*db, attacker).has_value());
    CHECK(call("GET", "/sync/pull", kClaim) == Handler::Unhandled);
    CHECK(!find_membership(*db, attacker).has_value());
    CHECK(call("POST", "/api/ledger/invites", 0) == Handler::Handled); // старый токен
    CHECK(call("GET", "/api/ledger/members", 0) == Handler::Unhandled);
    CHECK(call("POST", "/api/ledger/invites", kClaim) == Handler::Unhandled);

    jwks_server.stop();
    thread.join();
}
