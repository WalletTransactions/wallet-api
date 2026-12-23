// Юнит-тесты json_limits::within_depth — предел вложенности тела запроса,
// проверяемый ДО json::parse (issue #78, src/json_limits.hpp). Разбора JSON
// здесь нет: проверяется только подсчёт глубины по тексту, включая скобки
// внутри строковых литералов и экранирование.
#include "json_limits.hpp"

#include <cstddef>
#include <string>

#include "test_framework.hpp"

using json_limits::within_depth;

namespace {
std::size_t limit() { return static_cast<std::size_t>(json_limits::kMaxJsonDepth); }
} // namespace

TEST(within_depth_accepts_shallow_batch) {
    // Реальный батч синка — 3–4 уровня.
    CHECK(within_depth(R"({"batch_id":"b","changes":{"operation":[{"uuid":"u","amount":"1.00"}]}})"));
}

TEST(within_depth_accepts_empty_and_flat) {
    CHECK(within_depth(""));
    CHECK(within_depth("{}"));
    CHECK(within_depth("[]"));
}

TEST(within_depth_at_limit_passes_over_limit_fails) {
    // Ровно предел проходит, на один глубже — нет. Только открывающие скобки:
    // within_depth следит за максимумом глубины, баланс для него неважен.
    CHECK(within_depth(std::string(limit(), '[')));
    CHECK(!within_depth(std::string(limit() + 1, '[')));
}

TEST(within_depth_ignores_brackets_inside_strings) {
    // Скобки внутри строкового литерала не считаются вложенностью: реальная
    // глубина тут 1 (объект), сколько бы '[' ни было в значении.
    std::string many(limit() + 50, '[');
    CHECK(within_depth("{\"comment\":\"" + many + "\"}"));
}

TEST(within_depth_handles_escaped_quote_in_string) {
    // Экранированная кавычка \" не закрывает строку: следующие за ней '[' всё
    // ещё внутри строки и не считаются. Глубина — 1.
    std::string many(limit() + 50, '[');
    std::string body = "{\"c\":\"\\\"" + many + "\"}";
    CHECK(within_depth(body));
}
