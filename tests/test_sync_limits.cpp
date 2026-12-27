// Пределы /sync/* (wallet-api#81): размер страницы pull и квота на загрузку blob.
#include "blob.hpp"
#include "blob_quota.hpp"
#include "sync.hpp"

#include <chrono>
#include <limits>
#include <thread>

#include "httplib.h"
#include "nlohmann/json.hpp"
#include "test_framework.hpp"
#include "test_rsa_helper.hpp"

using nlohmann::json;
using std::chrono::hours;

namespace {

constexpr const char* kKid = "sync-limits-test-kid";

class LocalServer {
public:
    template <typename Configure>
    explicit LocalServer(Configure configure) {
        configure(server_);
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        while (!server_.is_running()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ~LocalServer() {
        server_.stop();
        if (thread_.joinable()) thread_.join();
    }
    int port() const { return port_; }

private:
    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
};

} // namespace

TEST(pull_limit_is_clamped) {
    CHECK_EQ(syncapi::clamp_pull_limit(500), 500);
    CHECK_EQ(syncapi::clamp_pull_limit(1), 1);
    CHECK_EQ(syncapi::clamp_pull_limit(1000), 1000);
    CHECK_EQ(syncapi::clamp_pull_limit(0), 1);
    CHECK_EQ(syncapi::clamp_pull_limit(-5), 1);
    CHECK_EQ(syncapi::clamp_pull_limit(1001), 1000);
    CHECK_EQ(syncapi::clamp_pull_limit(4294967295LL), 1000); // раньше становился -1
    CHECK_EQ(syncapi::clamp_pull_limit(std::numeric_limits<int64_t>::max()), 1000);
}

TEST(blob_quota_limits_count_and_bytes_per_user) {
    blob_quota::Quota q({3, 100, hours(24)});
    auto t = blob_quota::Clock::now();
    CHECK_EQ(q.reserve("a", 10, t), 0L);
    CHECK_EQ(q.reserve("a", 10, t), 0L);
    CHECK(q.reserve("a", 81, t) > 0); // по байтам
    CHECK_EQ(q.reserve("a", 80, t), 0L);
    CHECK(q.reserve("a", 0, t) > 0); // по числу
    CHECK_EQ(q.reserve("b", 100, t), 0L); // у другого — своя
}

TEST(blob_quota_refund_and_window) {
    blob_quota::Quota q({1, 100, hours(24)});
    auto t = blob_quota::Clock::now();
    CHECK_EQ(q.reserve("a", 100, t), 0L);
    q.refund("a", 100); // дубль: место возвращается
    CHECK_EQ(q.reserve("a", 100, t), 0L);
    CHECK_EQ(q.reserve("a", 1, t + hours(23)), 3600L);
    CHECK_EQ(q.reserve("a", 1, t + hours(24)), 0L);
    CHECK_EQ(q.reserve("b", 1, t + hours(49)), 0L);
    CHECK_EQ(q.tracked_users(), std::size_t{1}); // истёкшие не копятся
    q.refund("nobody", 5);
}

// Квота исчерпана — 429 до базы (db_pool пуст: дойди запрос до неё, тест упал бы).
TEST(blob_upload_over_quota_is_429) {
    TestRsaKey key;
    std::string jwks_body = make_test_jwks(key, kKid);
    LocalServer jwks_server([&](httplib::Server& s) {
        s.Get("/.well-known/jwks.json",
              [&](const httplib::Request&, httplib::Response& res) { res.set_content(jwks_body, "application/json"); });
    });
    AppState state;
    state.ledger_icon_upload = true;
    state.jwks = std::make_unique<jwks::Cache>("http://127.0.0.1:" + std::to_string(jwks_server.port()));
    for (int i = 0; i < 500; ++i) REQUIRE(state.blob_quota.reserve("user-1", 1) == 0);

    LocalServer api([&](httplib::Server& s) { blobapi::register_routes(s, state); });
    httplib::Client client("127.0.0.1", api.port());
    auto exp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() + 900;
    json claims = {{"sub", "user-1"}, {"iss", "google-auth"}, {"aud", json::array({"wallet-api"})}, {"scope", "wallet:write"}, {"exp", exp}};
    auto res = client.Post("/sync/blobs", {{"Authorization", "Bearer " + make_test_jwt(key, kKid, claims)}}, "png",
                           "application/octet-stream");
    REQUIRE(res);
    CHECK_EQ(res->status, 429);
    CHECK_EQ(json::parse(res->body).value("error", std::string{}), std::string("blob_quota_exceeded"));
    CHECK(!res->get_header_value("Retry-After").empty());
}
