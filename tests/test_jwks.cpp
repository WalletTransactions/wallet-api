// Поведение кэша JWKS (wallet-common#11): обновление не держит общий лок данных,
// неизвестные kid кэшируются отрицательно и лимитируются по частоте (защита от
// DoS штормом случайных kid), а выведенный из ротации ключ ещё принимается в
// пределах grace-окна. Фейковый JWKS-сервер считает число обращений — так видно,
// что шторм не превращается в шторм HTTP-запросов.
//
// Тест живёт в wallet-api, потому что у самого wallet-common нет сборочного
// харнесса; util/jwks.cpp уже слинкован в wallet_api_tests (см. CMakeLists.txt).
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"
#include "nlohmann/json.hpp"
#include "test_framework.hpp"
#include "util/jwks.hpp"

using namespace std::chrono_literals;
using nlohmann::json;

namespace {

// Валидные base64url n/e (кэш их декодирует — значения произвольны, лишь бы
// декодировались без исключения).
constexpr const char* kN = "abcdABCD1234-_";
constexpr const char* kE = "AQAB";

std::string jwks_body(const std::vector<std::string>& kids) {
    json keys = json::array();
    for (const auto& kid : kids) {
        keys.push_back(json{{"kty", "RSA"}, {"kid", kid}, {"n", kN}, {"e", kE}});
    }
    return json{{"keys", keys}}.dump();
}

// Фейковый auth-сервис: отдаёт текущее тело JWKS и считает, сколько раз кэш к
// нему сходил. Тело можно подменить (ротация/вывод ключа).
class CountingJwksServer {
public:
    explicit CountingJwksServer(std::string body) : body_(std::move(body)) {
        server_.Get("/.well-known/jwks.json", [this](const httplib::Request&, httplib::Response& res) {
            hits_.fetch_add(1);
            std::lock_guard<std::mutex> lock(mu_);
            res.set_content(body_, "application/json");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        while (!server_.is_running()) std::this_thread::sleep_for(1ms);
    }
    ~CountingJwksServer() {
        server_.stop();
        if (thread_.joinable()) thread_.join();
    }
    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }
    int hits() const { return hits_.load(); }
    void set_body(std::string body) {
        std::lock_guard<std::mutex> lock(mu_);
        body_ = std::move(body);
    }

private:
    std::mutex mu_;
    std::string body_;
    std::atomic<int> hits_{0};
    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
};

jwks::Cache::Tuning fast_tuning() {
    jwks::Cache::Tuning t;
    t.min_refresh_interval = 0ms; // по умолчанию без лимита — каждый промах может обновить
    t.negative_ttl = 10s;
    t.grace_window = 10s;
    return t;
}

} // namespace

TEST(jwks_startup_loads_and_serves_known_kid) {
    CountingJwksServer srv(jwks_body({"k1"}));
    jwks::Cache cache(srv.base_url(), fast_tuning());
    CHECK(srv.hits() == 1); // загрузка при старте (fail-fast)
    CHECK(cache.find("k1").has_value());
    CHECK(srv.hits() == 1); // известный kid берётся из кэша, без похода в сеть
}

TEST(jwks_negative_cache_blocks_repeat_refresh) {
    CountingJwksServer srv(jwks_body({"k1"}));
    auto t = fast_tuning(); // min_refresh_interval = 0: лимит частоты не мешает
    jwks::Cache cache(srv.base_url(), t);
    CHECK(srv.hits() == 1); // старт

    CHECK(!cache.find("unknown").has_value());
    const int after_first = srv.hits(); // первый промах обновил один раз
    CHECK(after_first == 2);

    // Повтор того же неизвестного kid в пределах negative_ttl — без похода в сеть.
    CHECK(!cache.find("unknown").has_value());
    CHECK(!cache.find("unknown").has_value());
    CHECK(srv.hits() == after_first);
}

TEST(jwks_rate_limit_caps_refresh_on_unknown_kid_storm) {
    CountingJwksServer srv(jwks_body({"k1"}));
    auto t = fast_tuning();
    t.min_refresh_interval = 60s; // старт только что сходил — в окне больше не ходим
    t.negative_ttl = 0ms;         // negative-cache не мешает: чистим лимитом частоты
    jwks::Cache cache(srv.base_url(), t);
    CHECK(srv.hits() == 1); // старт выставил last_refresh

    // Шторм РАЗНЫХ неизвестных kid: negative-cache каждый из них не поймает, но
    // лимит частоты не даёт обновлению сорваться в шторм HTTP.
    for (int i = 0; i < 50; ++i) {
        CHECK(!cache.find("storm-" + std::to_string(i)).has_value());
    }
    CHECK(srv.hits() == 1); // ни одного лишнего похода за JWKS
}

TEST(jwks_refresh_picks_up_rotated_key) {
    CountingJwksServer srv(jwks_body({"k1"}));
    jwks::Cache cache(srv.base_url(), fast_tuning());
    CHECK(cache.find("k1").has_value());

    srv.set_body(jwks_body({"k1", "k2"})); // ротация: добавился новый ключ
    CHECK(cache.find("k2").has_value());    // промах → обновление → ключ найден
    CHECK(cache.find("k1").has_value());    // старый всё ещё на месте
}

TEST(jwks_grace_window_keeps_then_drops_rotated_out_key) {
    auto t = fast_tuning();
    t.grace_window = 200ms;
    CountingJwksServer srv(jwks_body({"k1"}));
    jwks::Cache cache(srv.base_url(), t);
    CHECK(cache.find("k1").has_value());

    // Ключ выведен из JWKS. Обновление (через промах по неизвестному kid)
    // помечает k1 выведенным, но в пределах grace он ещё принимается.
    srv.set_body(jwks_body({}));
    CHECK(!cache.find("gone").has_value()); // триггерит refresh на пустой JWKS
    CHECK(cache.find("k1").has_value());     // в пределах grace — ещё валиден

    std::this_thread::sleep_for(350ms); // пережидаем grace_window
    CHECK(!cache.find("k1").has_value());  // grace истёк — ключ больше не принимается
}
