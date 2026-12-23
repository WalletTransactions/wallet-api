// Юнит-тесты чисто табличного описания протокола синка (sync_repo.hpp) —
// то немногое в sync_repo.cpp, что не требует живого Postgres. Сам
// push_batch()/pull_*_stream() (SQL, транзакции, дедлок 2026-09-04, который
// они когда-то ловили) — материал для tests_integration/, см. её README:
// без реальной базы это честно не проверить, а притворяться, что проверено
// (фейковый db::Database) значило бы вносить абстракцию в прод-код только
// ради теста.
//
// Ценность этих тестов узкая, но конкретная: опечатка при добавлении новой
// таблицы в TableSpec (например, забытое numeric-поле или не тот scope)
// иначе всплыла бы только на реальном push/pull, а тут — сразу.
#include "sync_repo.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

#include "test_framework.hpp"

using sync_repo::pull_tables;
using sync_repo::push_tables;
using sync_repo::Scope;
using sync_repo::TableSpec;

namespace {

const TableSpec* find(const std::vector<TableSpec>& tables, const std::string& name) {
    for (const auto& t : tables) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

bool has_duplicates(const std::vector<TableSpec>& tables) {
    std::set<std::string> seen;
    for (const auto& t : tables) {
        if (!seen.insert(t.name).second) return true;
    }
    return false;
}

} // namespace

TEST(push_tables_has_no_duplicate_names) {
    CHECK(!has_duplicates(push_tables()));
}

TEST(pull_tables_has_no_duplicate_names) {
    CHECK(!has_duplicates(pull_tables()));
}

TEST(push_includes_icon) {
    // icon (метаданные — не содержимое, см. sync_repo.hpp, шапка файла)
    // теперь обычная синхронизируемая таблица, как и остальные восемь.
    CHECK(find(push_tables(), "icon") != nullptr);
}

TEST(pull_tables_equals_push_tables) {
    // Раньше отличалось на "icon" (pull-only) — теперь push и pull видят
    // ровно один и тот же набор таблиц (см. sync_repo.hpp, pull_tables()).
    CHECK_EQ(pull_tables().size(), push_tables().size());
    for (const auto& t : push_tables()) {
        CHECK(find(pull_tables(), t.name) != nullptr);
    }
}

TEST(icon_content_sha256_is_hex_column) {
    // См. TableSpec::hex_columns — content_sha256 (bytea) кодируется как
    // hex-строка на границе протокола, не голыми байтами (db.hpp: сырые
    // байты параметром SQL передавать нельзя, см. util/hex.hpp).
    const TableSpec* icon = find(push_tables(), "icon");
    REQUIRE(icon != nullptr);
    CHECK_EQ(icon->hex_columns.size(), static_cast<std::size_t>(1));
    CHECK(std::find(icon->hex_columns.begin(), icon->hex_columns.end(), "content_sha256") !=
          icon->hex_columns.end());
}

TEST(hex_columns_is_always_a_subset_of_columns) {
    // Тот же класс проверки, что numeric_columns_is_always_a_subset_of_columns
    // ниже — patch в build_candidates ссылается на колонку по имени, опечатка
    // сломала бы SQL на реальной таблице, а не здесь.
    for (const auto& t : pull_tables()) {
        for (const auto& hex_col : t.hex_columns) {
            bool found = std::find(t.columns.begin(), t.columns.end(), hex_col) != t.columns.end();
            CHECK(found);
        }
    }
}

TEST(numeric_columns_is_always_a_subset_of_columns) {
    // См. sync_repo.hpp: numeric_columns патчится в pull-запросе через
    // jsonb_build_object(col::text) поверх to_jsonb(t.*) — колонки не из
    // columns там взяться не может, а если она туда попадёт по ошибке,
    // сгенерированный SQL сломается на реальной таблице (но лучше поймать
    // это здесь, а не по факту 500-й ошибки).
    for (const auto& t : pull_tables()) {
        for (const auto& numeric_col : t.numeric_columns) {
            bool found =
                std::find(t.columns.begin(), t.columns.end(), numeric_col) != t.columns.end();
            CHECK(found);
        }
    }
}

TEST(operation_amount_is_numeric) {
    // Это и есть колонка из README wallet-api, "Синхронизация" — amount
    // должен прийти строкой на pull, не голым JSON-числом (иначе то самое
    // "amount as number" из README снова тихо вернётся).
    const TableSpec* operation = find(push_tables(), "operation");
    REQUIRE(operation != nullptr);
    CHECK_EQ(operation->numeric_columns.size(), static_cast<std::size_t>(1));
    CHECK(std::find(operation->numeric_columns.begin(), operation->numeric_columns.end(),
                     "amount") != operation->numeric_columns.end());
}

TEST(currency_pair_rate_rate_is_numeric) {
    const TableSpec* rate_table = find(push_tables(), "currency_pair_rate");
    REQUIRE(rate_table != nullptr);
    CHECK_EQ(rate_table->numeric_columns.size(), static_cast<std::size_t>(1));
    CHECK(std::find(rate_table->numeric_columns.begin(), rate_table->numeric_columns.end(),
                     "rate") != rate_table->numeric_columns.end());
}

TEST(currency_pair_rate_date_is_date_only_column) {
    // См. TableSpec::date_only_columns — upsert_row обрезает "date" до
    // "yyyy-MM-dd" явно (вторая линия обороны поверх клиента, который тоже
    // больше не должен слать время — см. Android SyncEngine.collectDirty):
    // два локальных дубля одной даты с разным временем иначе бьются об
    // uq_currency_pair_rate_* при push (org/docs/TODO_mobile_sync.md).
    const TableSpec* rate_table = find(push_tables(), "currency_pair_rate");
    REQUIRE(rate_table != nullptr);
    CHECK_EQ(rate_table->date_only_columns.size(), static_cast<std::size_t>(1));
    CHECK(std::find(rate_table->date_only_columns.begin(), rate_table->date_only_columns.end(),
                     "date") != rate_table->date_only_columns.end());
}

TEST(date_only_columns_is_always_a_subset_of_columns) {
    // Тот же класс проверки, что hex_columns_is_always_a_subset_of_columns
    // выше.
    for (const auto& t : pull_tables()) {
        for (const auto& date_col : t.date_only_columns) {
            bool found = std::find(t.columns.begin(), t.columns.end(), date_col) != t.columns.end();
            CHECK(found);
        }
    }
}

TEST(only_amount_and_rate_tables_have_numeric_columns) {
    // Отрицательный вариант предыдущих двух тестов — на случай, если
    // numeric_columns однажды повесят не на ту таблицу по ошибке copy-paste.
    for (const auto& t : push_tables()) {
        if (t.name == "operation" || t.name == "currency_pair_rate" || t.name == "operation_template" ||
            t.name == "operation_template_step") {
            continue;
        }
        CHECK(t.numeric_columns.empty());
    }
}

TEST(ledger_data_tables_have_ledger_only_scope) {
    for (const char* name : {"account", "account_operating", "account_asset", "counterparty", "account_debt",
                             "operation", "operation_link", "currency_conversion", "operation_template",
                             "operation_template_step"}) {
        const TableSpec* t = find(push_tables(), name);
        REQUIRE(t != nullptr);
        CHECK(t->scope == Scope::LedgerOnly);
    }
}

TEST(account_requires_category_kind_column) {
    // change category-kind-income-expense, D4: колонка обязательная — без
    // optional_columns, строка account без неё даёт 400 invalid_row.
    const TableSpec* t = find(push_tables(), "account");
    REQUIRE(t != nullptr);
    CHECK(std::find(t->columns.begin(), t->columns.end(), "category_kind") != t->columns.end());
    CHECK(std::find(t->optional_columns.begin(), t->optional_columns.end(), "category_kind") ==
          t->optional_columns.end());
}

TEST(account_asset_requires_all_business_columns) {
    // design D2 capital-assets: все три поля обязательны (нет optional_columns).
    const TableSpec* t = find(push_tables(), "account_asset");
    REQUIRE(t != nullptr);
    CHECK(t->columns == std::vector<std::string>({"asset_type", "include_in_net_worth", "comment"}));
    CHECK(t->optional_columns.empty());
    CHECK(t->numeric_columns.empty());
}

TEST(counterparty_and_account_debt_columns_match_design) {
    // change debts, design D1–D3: icon_uuid и due_date — необязательные, с NULL.
    const TableSpec* cp = find(push_tables(), "counterparty");
    REQUIRE(cp != nullptr);
    CHECK(cp->columns == std::vector<std::string>({"name", "comment", "icon_uuid", "is_archived"}));
    CHECK(cp->optional_columns == std::vector<std::string>({"icon_uuid"}));
    CHECK(sync_repo::optional_kind(*cp, "icon_uuid") == sync_repo::OptionalKind::Uuid);

    const TableSpec* debt = find(push_tables(), "account_debt");
    REQUIRE(debt != nullptr);
    CHECK(debt->columns == std::vector<std::string>({"counterparty_uuid", "comment", "due_date"}));
    CHECK(debt->optional_columns == std::vector<std::string>({"due_date"}));
    CHECK(sync_repo::optional_kind(*debt, "due_date") == sync_repo::OptionalKind::Date);
    CHECK(debt->numeric_columns.empty());
    CHECK(debt->date_only_columns.empty());
}

TEST(apply_order_covers_push_tables_and_puts_parents_first) {
    const auto& order = sync_repo::apply_order();
    std::set<std::string> ordered(order.begin(), order.end());
    std::set<std::string> pushed;
    for (const auto& t : push_tables()) pushed.insert(t.name);
    CHECK(ordered == pushed);
    CHECK_EQ(ordered.size(), order.size());

    auto pos = [&](const std::string& name) { return std::find(order.begin(), order.end(), name) - order.begin(); };
    // Ссылающаяся таблица применяется после той, на которую ссылается —
    // иначе батч «новый кошелёк-актив» упал бы на 23503.
    for (const auto& ref : sync_repo::sync_table_refs()) {
        CHECK(pos(ref.parent) < pos(ref.child));
    }
    CHECK_EQ(pos("account_asset"), pos("account_operating") + 1);
    // change debts, spec sync-push: account_asset → counterparty → account_debt → operation.
    CHECK_EQ(pos("counterparty"), pos("account_asset") + 1);
    CHECK_EQ(pos("account_debt"), pos("counterparty") + 1);
    CHECK_EQ(pos("operation"), pos("account_debt") + 1);
    const std::vector<std::string> expected = {
        "icon", "currency", "currency_pair", "currency_pair_rate", "currency_conversion", "account",
        "account_operating", "account_asset", "counterparty", "account_debt", "operation", "operation_link",
        "operation_template", "operation_template_step"};
    CHECK(order == expected);
}

TEST(reference_tables_have_reference_or_ledger_scope) {
    for (const char* name :
         {"currency", "currency_pair", "currency_pair_rate", "icon"}) {
        const TableSpec* t = find(pull_tables(), name);
        REQUIRE(t != nullptr);
        CHECK(t->scope == Scope::ReferenceOrLedger);
    }
}

TEST(currency_pair_rate_conflicts_on_natural_key_not_uuid) {
    // См. TableSpec::conflict_columns — два офлайн-устройства могут прислать
    // РАЗНЫЕ uuid на одну и ту же (ledger, пара, дата): `ON CONFLICT (uuid)`
    // это не поймает, INSERT падает прямо на uq_currency_pair_rate_ledger
    // (23505), не доходя до ON CONFLICT (реальный кейс, POST /sync/push, см.
    // org/docs/TODO_mobile_sync.md). Резолвим по естественному ключу — тому
    // же, что уже использует клиент (WalletDbCRUD.InsertOrReplaceRate).
    const TableSpec* rate_table = find(push_tables(), "currency_pair_rate");
    REQUIRE(rate_table != nullptr);
    std::vector<std::string> expected = {"ledger_id", "currency_pair_uuid", "date"};
    CHECK(rate_table->conflict_columns == expected);
    // conflict_where — предикат частичного индекса-арбитра
    // (uq_currency_pair_rate_ledger), без него Postgres не примет частичный
    // индекс как arbiter (см. upsert_row).
    CHECK(!rate_table->conflict_where.empty());
}

TEST(conflict_columns_is_ledger_id_or_a_subset_of_columns) {
    // Тот же класс проверки, что hex/numeric/date_only_columns выше — но
    // conflict_columns вправе содержать ещё и "ledger_id" (общая колонка,
    // не бизнес-колонка из TableSpec::columns, см. upsert_row).
    for (const auto& t : pull_tables()) {
        for (const auto& col : t.conflict_columns) {
            bool ok = col == "ledger_id" ||
                      std::find(t.columns.begin(), t.columns.end(), col) != t.columns.end();
            CHECK(ok);
        }
    }
}

TEST(only_currency_pair_rate_has_conflict_columns) {
    // Отрицательный вариант — на случай, если conflict_columns однажды
    // повесят не на ту таблицу по ошибке copy-paste (см.
    // only_amount_and_rate_tables_have_numeric_columns выше).
    for (const auto& t : push_tables()) {
        if (t.name == "currency_pair_rate") continue;
        CHECK(t.conflict_columns.empty());
    }
}

TEST(create_only_violation_allows_only_new_operations) {
    using nlohmann::json;
    using sync_repo::create_only_violation;
    json op = {{"uuid", "u"}, {"amount", "1"}};
    CHECK(create_only_violation(json{{"operation", json::array({op})}}).empty());
    CHECK(create_only_violation(json::object()).empty());
    json not_deleted = op;
    not_deleted["deleted"] = false;
    CHECK(create_only_violation(json{{"operation", json::array({not_deleted})}}).empty());

    CHECK_EQ(create_only_violation(json{{"operation", json::array({op})}, {"account", json::array()}}),
             std::string("only_operation"));
    CHECK_EQ(create_only_violation(json{{"operation_link", json::array()}}), std::string("only_operation"));
    CHECK_EQ(create_only_violation(json{{"operation", json::object()}}), std::string("only_operation"));
    CHECK_EQ(create_only_violation(json{{"operation", json::array({1})}}), std::string("only_operation"));
    CHECK_EQ(create_only_violation(json::array()), std::string("only_operation"));

    json deleted = op;
    deleted["deleted"] = true;
    CHECK_EQ(create_only_violation(json{{"operation", json::array({deleted})}}), std::string("delete_not_allowed"));
    deleted["deleted"] = "yes"; // не булево — тоже нельзя
    CHECK_EQ(create_only_violation(json{{"operation", json::array({deleted})}}), std::string("delete_not_allowed"));
}

// --- Каскад мягкого удаления (changes cascade-link-tombstones, cascade-asset-tombstones) ---

namespace {

bool sql_has(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

const sync_repo::CascadeRule& rule_for(const std::string& child) {
    for (const auto& r : sync_repo::cascade_rules()) {
        if (r.child == child) return r;
    }
    throw std::runtime_error("нет правила каскада для " + child);
}

// Ссылка child.<column> → parent есть в sync_table_refs() напрямую или (для
// общего uuid кошелька) через одну промежуточную таблицу по тому же uuid.
bool references(const std::string& child, const std::string& column, const std::string& parent) {
    auto direct = [](const std::string& c, const std::string& col, const std::string& p) {
        for (const auto& ref : sync_repo::sync_table_refs()) {
            if (ref.child == c && ref.parent == p && ref.child_columns.back() == col) return true;
        }
        return false;
    };
    if (direct(child, column, parent)) return true;
    if (column != "uuid") return false;
    for (const auto& ref : sync_repo::sync_table_refs()) {
        if (ref.child == child && ref.child_columns.back() == "uuid" && direct(ref.parent, "uuid", parent)) return true;
    }
    return false;
}

} // namespace

TEST(cascade_rules_follow_sync_table_refs) {
    CHECK_EQ(sync_repo::cascade_rules().size(), 4u);
    for (const auto& rule : sync_repo::cascade_rules()) {
        CHECK(find(push_tables(), rule.child) != nullptr);
        for (const auto& p : rule.parents) {
            CHECK(find(push_tables(), p.table) != nullptr);
            CHECK(references(rule.child, p.child_column, p.table));
        }
    }
}

TEST(cascade_inputs_for_links_collect_deleted_operations_and_live_links) {
    using nlohmann::json;
    json changes = {
        {"operation", json::array({json{{"uuid", "op-del"}, {"deleted", true}},
                                   json{{"uuid", "op-live"}},
                                   json{{"uuid", "op-false"}, {"deleted", false}},
                                   json{{"deleted", true}}, // без uuid — пропуск
                                   1})},
        {"operation_link", json::array({json{{"uuid", "link-live"}},
                                        json{{"uuid", "link-false"}, {"deleted", false}},
                                        json{{"uuid", "link-del"}, {"deleted", true}}})},
        {"account", json::array({json{{"uuid", "acc"}, {"deleted", true}}})},
    };
    auto in = sync_repo::cascade_inputs(changes, rule_for("operation_link"));
    // operation — родитель дважды (main_uuid, link_uuid), uuid не дублируется.
    CHECK(in.deleted_parents == std::vector<std::string>{"op-del"});
    CHECK(in.live_children == (std::vector<std::string>{"link-live", "link-false"}));
    CHECK(!in.empty());
}

TEST(cascade_inputs_for_assets_collect_deleted_wallets_and_live_assets) {
    using nlohmann::json;
    json changes = {
        {"account", json::array({json{{"uuid", "w1"}, {"deleted", true}}, json{{"uuid", "w3"}}})},
        {"account_operating", json::array({json{{"uuid", "w1"}, {"deleted", true}},
                                           json{{"uuid", "w2"}, {"deleted", true}}})},
        {"account_asset", json::array({json{{"uuid", "w4"}}, json{{"uuid", "w5"}, {"deleted", true}}})},
        {"operation", json::array({json{{"uuid", "op"}, {"deleted", true}}})},
    };
    auto in = sync_repo::cascade_inputs(changes, rule_for("account_asset"));
    CHECK(in.deleted_parents == (std::vector<std::string>{"w1", "w2"}));
    CHECK(in.live_children == std::vector<std::string>{"w4"});
}

TEST(cascade_inputs_for_debts_collect_deleted_wallets_and_live_debts) {
    // change debts, design D4: удаление кошелька гасит account_debt, контрагент
    // родителем не считается.
    using nlohmann::json;
    json changes = {
        {"account", json::array({json{{"uuid", "w1"}, {"deleted", true}}})},
        {"account_operating", json::array({json{{"uuid", "w2"}, {"deleted", true}}})},
        {"counterparty", json::array({json{{"uuid", "cp"}, {"deleted", true}}})},
        {"account_debt", json::array({json{{"uuid", "w3"}}, json{{"uuid", "w4"}, {"deleted", true}}})},
    };
    auto in = sync_repo::cascade_inputs(changes, rule_for("account_debt"));
    CHECK(in.deleted_parents == (std::vector<std::string>{"w2", "w1"}));
    CHECK(in.live_children == std::vector<std::string>{"w3"});

    std::string sql = sync_repo::build_cascade_sql(rule_for("account_debt"));
    CHECK(sql_has(sql, "UPDATE account_debt c SET deleted_at = now()"));
    CHECK(sql_has(sql, "FROM account_operating p WHERE"));
    CHECK(sql_has(sql, "FROM account p WHERE"));
    CHECK(!sql_has(sql, "counterparty p"));
}

TEST(deleted_uuids_collects_only_deleted_rows_of_table) {
    using nlohmann::json;
    json changes = {
        {"counterparty", json::array({json{{"uuid", "a"}, {"deleted", true}}, json{{"uuid", "b"}},
                                      json{{"uuid", "c"}, {"deleted", "yes"}}, json{{"deleted", true}},
                                      json{{"uuid", "a"}, {"deleted", true}}})},
        {"account", json::array({json{{"uuid", "x"}, {"deleted", true}}})},
    };
    CHECK(sync_repo::deleted_uuids(changes, "counterparty") == std::vector<std::string>{"a"});
    CHECK(sync_repo::deleted_uuids(changes, "account_debt").empty());
    CHECK(sync_repo::deleted_uuids(json::array(), "counterparty").empty());
}

TEST(counterparty_in_use_sql_checks_live_debts_of_deleted_counterparties) {
    std::string sql = sync_repo::counterparty_in_use_sql();
    CHECK(sql_has(sql, "FROM counterparty c"));
    CHECK(sql_has(sql, "c.uuid = ANY($2::uuid[])"));
    CHECK(sql_has(sql, "c.deleted_at IS NOT NULL"));
    CHECK(sql_has(sql, "d.counterparty_uuid = c.uuid AND d.deleted_at IS NULL"));
}

TEST(cascade_inputs_is_empty_without_deletes_or_children) {
    using nlohmann::json;
    const auto& links = rule_for("operation_link");
    CHECK(sync_repo::cascade_inputs(json::object(), links).empty());
    CHECK(sync_repo::cascade_inputs(json::array(), links).empty());
    CHECK(sync_repo::cascade_inputs(json{{"operation", json::object()}}, links).empty());
    CHECK(sync_repo::cascade_inputs(json{{"operation", json::array({json{{"uuid", "op"}}})}}, links).empty());
    // Не-булево deleted не бросает и не считается удалением.
    CHECK(sync_repo::cascade_inputs(json{{"operation", json::array({json{{"uuid", "op"}, {"deleted", "yes"}}})}},
                                    links)
              .deleted_parents.empty());
}

TEST(build_cascade_sql_checks_every_parent_and_dedupes_columns) {
    std::string links = sync_repo::build_cascade_sql(rule_for("operation_link"));
    CHECK(sql_has(links, "UPDATE operation_link c SET deleted_at = now(), seq = $2, updated_by = $3"));
    CHECK(sql_has(links, "c.main_uuid = ANY($4::uuid[]) OR c.link_uuid = ANY($4::uuid[]) OR c.uuid = ANY($5::uuid[])"));
    CHECK(sql_has(links, "FROM operation p WHERE p.ledger_id = c.ledger_id AND p.uuid = c.main_uuid"));
    CHECK(sql_has(links, "FROM operation p WHERE p.ledger_id = c.ledger_id AND p.uuid = c.link_uuid"));

    std::string assets = sync_repo::build_cascade_sql(rule_for("account_asset"));
    // Оба родителя — по uuid: колонка в списке кандидатов одна.
    CHECK(sql_has(assets, "(c.uuid = ANY($4::uuid[]) OR c.uuid = ANY($5::uuid[]))"));
    CHECK(sql_has(assets, "FROM account_operating p WHERE"));
    CHECK(sql_has(assets, "FROM account p WHERE"));
    CHECK(sql_has(assets, "RETURNING 1"));
}

TEST(pg_array_literal_joins_values_in_braces) {
    using sync_repo::pg_array_literal;
    CHECK_EQ(pg_array_literal({}), std::string("{}"));
    CHECK_EQ(pg_array_literal({"a"}), std::string("{a}"));
    CHECK_EQ(pg_array_literal({"a", "b"}), std::string("{a,b}"));
}

// --- Необязательные колонки push (change currency-ui-tweaks, design D2) ---

namespace {

bool has(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

nlohmann::json currency_row() {
    return nlohmann::json{{"uuid", "11111111-1111-1111-1111-111111111111"},
                          {"name", "Тенге"},
                          {"iso_code", "KZT"},
                          {"icon_uuid", "22222222-2222-2222-2222-222222222222"},
                          {"symbol", "₸"},
                          {"precision", 2}};
}

} // namespace

TEST(optional_columns_is_always_a_subset_of_columns) {
    for (const auto& t : push_tables()) {
        for (const auto& col : t.optional_columns) {
            CHECK(std::find(t.columns.begin(), t.columns.end(), col) != t.columns.end());
        }
    }
}

TEST(only_known_columns_are_optional) {
    // account.kind и прочие бизнес-колонки остаются обязательными (design D3
    // currency-ui-tweaks); необязательные — show_in_equivalent и две колонки
    // с NULL из change debts (design D3).
    for (const auto& t : push_tables()) {
        if (t.name == "currency") {
            CHECK(t.optional_columns == std::vector<std::string>({"show_in_equivalent"}));
            CHECK(t.optional_kinds.empty());
        } else if (t.name == "counterparty") {
            CHECK(t.optional_columns == std::vector<std::string>({"icon_uuid"}));
        } else if (t.name == "account_debt") {
            CHECK(t.optional_columns == std::vector<std::string>({"due_date"}));
        } else if (t.name == "operation_template") {
            CHECK(t.optional_columns ==
                  std::vector<std::string>({"total_amount", "frequency", "start_date", "end_date"}));
        } else if (t.name == "operation_template_step") {
            CHECK(t.optional_columns == std::vector<std::string>({"amount_value", "commission_of_num"}));
        } else {
            CHECK(t.optional_columns.empty());
        }
        for (const auto& [col, kind] : t.optional_kinds) {
            (void)kind;
            CHECK(std::find(t.optional_columns.begin(), t.optional_columns.end(), col) != t.optional_columns.end());
        }
    }
}

namespace {

nlohmann::json debt_row() {
    return nlohmann::json{{"uuid", "33333333-3333-3333-3333-333333333333"},
                          {"counterparty_uuid", "44444444-4444-4444-4444-444444444444"},
                          {"comment", "заём"}};
}

std::string invalid_row_detail(const TableSpec& spec, const nlohmann::json& row) {
    try {
        sync_repo::build_upsert(spec, "ledger", "device", 7, row);
    } catch (const sync_repo::InvalidRow& e) {
        return e.detail;
    }
    return "";
}

} // namespace

namespace {

nlohmann::json route_step_row() {
    return nlohmann::json{{"uuid", "55555555-5555-5555-5555-555555555555"},
                          {"from_currency_uuid", "66666666-6666-6666-6666-666666666666"},
                          {"to_currency_uuid", "77777777-7777-7777-7777-777777777777"},
                          {"num", 2},
                          {"currency_pair_uuid", "88888888-8888-8888-8888-888888888888"},
                          {"is_reverse", true}};
}

} // namespace

TEST(currency_conversion_is_ledger_only_route_step) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    CHECK(t->scope == Scope::LedgerOnly);
    CHECK_EQ(t->columns.size(), static_cast<size_t>(5));
    CHECK(t->conflict_columns.empty());
}

TEST(build_upsert_route_step_valid_rows_pass_for_every_num) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    for (int num : {1, 2, 3}) {
        auto row = route_step_row();
        row["num"] = num;
        CHECK_EQ(invalid_row_detail(*t, row), std::string(""));
    }
    // Мягкое удаление шага несёт те же колонки и тоже проходит.
    auto deleted = route_step_row();
    deleted["deleted"] = true;
    CHECK_EQ(invalid_row_detail(*t, deleted), std::string(""));
}

TEST(build_upsert_route_step_rejects_num_outside_1_to_3_naming_field) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    for (int num : {0, 4, -1}) {
        auto row = route_step_row();
        row["num"] = num;
        std::string detail = invalid_row_detail(*t, row);
        CHECK(detail.find("num") != std::string::npos);
    }
    // Не целое число — тоже не шаг.
    auto row = route_step_row();
    row["num"] = "2";
    CHECK(invalid_row_detail(*t, row).find("num") != std::string::npos);
    row["num"] = 1.5;
    CHECK(invalid_row_detail(*t, row).find("num") != std::string::npos);
}

TEST(build_upsert_route_step_rejects_same_from_and_to_currency) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    auto row = route_step_row();
    row["to_currency_uuid"] = row["from_currency_uuid"];
    std::string detail = invalid_row_detail(*t, row);
    CHECK(detail.find("from_currency_uuid") != std::string::npos);
    CHECK(detail.find("to_currency_uuid") != std::string::npos);
}

TEST(build_upsert_route_step_requires_boolean_is_reverse) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    auto row = route_step_row();
    row["is_reverse"] = 1;
    CHECK(invalid_row_detail(*t, row).find("is_reverse") != std::string::npos);
    row["is_reverse"] = "true";
    CHECK(invalid_row_detail(*t, row).find("is_reverse") != std::string::npos);
}

TEST(build_upsert_route_step_upserts_by_ledger_and_uuid) {
    const TableSpec* t = find(push_tables(), "currency_conversion");
    REQUIRE(t != nullptr);
    auto q = sync_repo::build_upsert(*t, "ledger", "device", 7, route_step_row());
    CHECK(q.insert_sql.find("ON CONFLICT (ledger_id, uuid)") != std::string::npos);
    CHECK(q.update_set.find("WHERE currency_conversion.ledger_id") == std::string::npos);
}

TEST(build_upsert_debt_without_due_date_omits_column) {
    const TableSpec* debt = find(push_tables(), "account_debt");
    REQUIRE(debt != nullptr);
    auto q = sync_repo::build_upsert(*debt, "ledger", "device", 7, debt_row());
    CHECK(!has(q.insert_sql, "due_date"));
    CHECK(!has(q.update_set, "due_date"));
    CHECK_EQ(q.params.size(), static_cast<std::size_t>(7));
}

TEST(build_upsert_debt_due_date_value_and_null_go_through_nullif) {
    const TableSpec* debt = find(push_tables(), "account_debt");
    REQUIRE(debt != nullptr);
    auto row = debt_row();
    row["due_date"] = "2026-12-31";
    auto q = sync_repo::build_upsert(*debt, "ledger", "device", 7, row);
    CHECK(has(q.insert_sql, ", due_date) VALUES"));
    CHECK(has(q.insert_sql, "NULLIF($8, '')::date"));
    CHECK(has(q.update_set, "due_date = EXCLUDED.due_date"));
    REQUIRE(q.params.size() == static_cast<std::size_t>(8));
    CHECK_EQ(q.params.back(), std::string("2026-12-31"));

    row["due_date"] = nullptr; // явный null — снять срок
    auto cleared = sync_repo::build_upsert(*debt, "ledger", "device", 7, row);
    REQUIRE(cleared.params.size() == static_cast<std::size_t>(8));
    CHECK_EQ(cleared.params.back(), std::string(""));
    CHECK(has(cleared.insert_sql, "NULLIF($8, '')::date"));
}

TEST(build_upsert_rejects_bad_due_date_naming_field) {
    const TableSpec* debt = find(push_tables(), "account_debt");
    REQUIRE(debt != nullptr);
    for (const nlohmann::json& bad : {nlohmann::json("завтра"), nlohmann::json("2026-02-30"), nlohmann::json("2026-13-01"),
                                      nlohmann::json("2026-12-31T00:00:00"), nlohmann::json(20261231),
                                      nlohmann::json(true), nlohmann::json("")}) {
        auto row = debt_row();
        row["due_date"] = bad;
        CHECK(has(invalid_row_detail(*debt, row), "due_date"));
    }
    auto leap = debt_row();
    leap["due_date"] = "2028-02-29";
    CHECK_EQ(invalid_row_detail(*debt, leap), std::string(""));
}

TEST(build_upsert_counterparty_icon_uuid_is_nullable_uuid) {
    const TableSpec* cp = find(push_tables(), "counterparty");
    REQUIRE(cp != nullptr);
    nlohmann::json row = {{"uuid", "55555555-5555-5555-5555-555555555555"},
                          {"name", "Вася"},
                          {"comment", ""},
                          {"is_archived", false}};
    auto absent = sync_repo::build_upsert(*cp, "ledger", "device", 7, row);
    CHECK(!has(absent.insert_sql, "icon_uuid"));

    row["icon_uuid"] = nullptr;
    auto null_icon = sync_repo::build_upsert(*cp, "ledger", "device", 7, row);
    CHECK(has(null_icon.insert_sql, "NULLIF($8, '')::uuid"));

    row["icon_uuid"] = "66666666-6666-6666-6666-666666666666";
    CHECK_EQ(invalid_row_detail(*cp, row), std::string(""));
    row["icon_uuid"] = "не uuid";
    CHECK(has(invalid_row_detail(*cp, row), "icon_uuid"));
    row["icon_uuid"] = 5;
    CHECK(has(invalid_row_detail(*cp, row), "icon_uuid"));
    // Обязательная is_archived по-прежнему обязательна.
    row["icon_uuid"] = nullptr;
    row.erase("is_archived");
    CHECK_THROWS(sync_repo::build_upsert(*cp, "ledger", "device", 7, row));
}

TEST(build_upsert_omits_absent_optional_column_everywhere) {
    const TableSpec* currency = find(push_tables(), "currency");
    REQUIRE(currency != nullptr);
    auto q = sync_repo::build_upsert(*currency, "ledger", "device", 7, currency_row());
    CHECK(!has(q.insert_sql, "show_in_equivalent"));
    CHECK(!has(q.update_set, "show_in_equivalent"));
    CHECK(!has(q.update_by_uuid_set, "show_in_equivalent"));
    // 5 общих параметров + 5 бизнес-колонок без флага.
    CHECK_EQ(q.params.size(), static_cast<std::size_t>(10));
    // Остальные колонки на месте, guard общей строки тоже.
    CHECK(has(q.update_set, "symbol = EXCLUDED.symbol"));
    CHECK(has(q.update_set, "WHERE currency.ledger_id = EXCLUDED.ledger_id"));
}

TEST(build_upsert_includes_present_optional_column) {
    const TableSpec* currency = find(push_tables(), "currency");
    REQUIRE(currency != nullptr);
    auto row = currency_row();
    row["show_in_equivalent"] = false;
    auto q = sync_repo::build_upsert(*currency, "ledger", "device", 7, row);
    CHECK(has(q.insert_sql, ", show_in_equivalent) VALUES"));
    CHECK(has(q.update_set, "show_in_equivalent = EXCLUDED.show_in_equivalent"));
    CHECK(has(q.update_by_uuid_set, "show_in_equivalent = $11"));
    REQUIRE(q.params.size() == static_cast<std::size_t>(11));
    CHECK_EQ(q.params.back(), std::string("f"));
}

TEST(build_upsert_rejects_non_boolean_optional_column) {
    const TableSpec* currency = find(push_tables(), "currency");
    REQUIRE(currency != nullptr);
    auto row = currency_row();
    row["show_in_equivalent"] = "yes";
    std::string detail;
    try {
        sync_repo::build_upsert(*currency, "ledger", "device", 7, row);
    } catch (const sync_repo::InvalidRow& e) {
        detail = e.detail;
    }
    CHECK(has(detail, "show_in_equivalent"));
    row["show_in_equivalent"] = nullptr; // null — тоже не boolean
    CHECK_THROWS(sync_repo::build_upsert(*currency, "ledger", "device", 7, row));
}

TEST(build_upsert_still_requires_mandatory_columns) {
    const TableSpec* currency = find(push_tables(), "currency");
    REQUIRE(currency != nullptr);
    auto row = currency_row();
    row.erase("symbol");
    CHECK_THROWS(sync_repo::build_upsert(*currency, "ledger", "device", 7, row));
}

// --- Срок хранения tombstone (change purge-synced-tombstones) ---------------

TEST(reset_reason_none_for_zero_cursor_even_if_purged) {
    // Курсор 0 — не отставание: клиент и так читает с нуля.
    CHECK(sync_repo::reset_reason_for(0, 100, 500) == sync_repo::ResetReason::None);
}

TEST(reset_reason_ahead_when_cursor_beyond_head) {
    CHECK(sync_repo::reset_reason_for(146, 13, 0) == sync_repo::ResetReason::Ahead);
    // "ahead" проверяется первым: курсор не от этого потока вообще.
    CHECK(sync_repo::reset_reason_for(600, 550, 500) == sync_repo::ResetReason::Ahead);
}

TEST(reset_reason_purged_when_cursor_behind_purged_seq) {
    CHECK(sync_repo::reset_reason_for(40, 600, 500) == sync_repo::ResetReason::Purged);
    CHECK(sync_repo::reset_reason_for(499, 600, 500) == sync_repo::ResetReason::Purged);
}

TEST(reset_reason_none_when_cursor_equals_purged_seq_or_head) {
    CHECK(sync_repo::reset_reason_for(500, 600, 500) == sync_repo::ResetReason::None);
    CHECK(sync_repo::reset_reason_for(600, 600, 500) == sync_repo::ResetReason::None);
    CHECK(sync_repo::reset_reason_for(10, 600, 0) == sync_repo::ResetReason::None);
}

TEST(reset_reason_none_while_loading_from_zero_and_purged_seq_not_grown) {
    // Ручная проверка на test 2026-11-04: загрузка с нуля, первая страница
    // кончилась на 13, поток вычищен до 77 — без отметки начала загрузки
    // "purged" отправлял устройство снова на 0, бесконечно.
    CHECK(sync_repo::reset_reason_for(13, 78, 77, 77) == sync_repo::ResetReason::None);
    // Отметка с бóльшим purged_seq (чистка откатиться не может, но пусть) — тоже не отставание.
    CHECK(sync_repo::reset_reason_for(13, 78, 77, 90) == sync_repo::ResetReason::None);
}

TEST(reset_reason_purged_when_purged_seq_grew_since_load_started) {
    // Устройство начинало при purged_seq 77, бросило загрузку, выпало из
    // горизонта, поток вычищен дальше — удаления после 13 потеряны.
    CHECK(sync_repo::reset_reason_for(13, 120, 100, 77) == sync_repo::ResetReason::Purged);
    // Устройство грузилось с нуля ещё до любой чистки.
    CHECK(sync_repo::reset_reason_for(13, 120, 100, 0) == sync_repo::ResetReason::Purged);
    // "ahead" по-прежнему первым.
    CHECK(sync_repo::reset_reason_for(200, 120, 100, 100) == sync_repo::ResetReason::Ahead);
}

TEST(reset_reason_names) {
    CHECK_EQ(std::string(sync_repo::reset_reason_name(sync_repo::ResetReason::None)), std::string(""));
    CHECK_EQ(std::string(sync_repo::reset_reason_name(sync_repo::ResetReason::Ahead)), std::string("ahead"));
    CHECK_EQ(std::string(sync_repo::reset_reason_name(sync_repo::ResetReason::Purged)), std::string("purged"));
}

TEST(purge_order_matches_pull_tables) {
    // Новая таблица синка без места в порядке чистки — её tombstone копились
    // бы вечно, а её ссылки не держали бы родителей.
    std::set<std::string> order(sync_repo::purge_order().begin(), sync_repo::purge_order().end());
    std::set<std::string> pulled;
    for (const auto& t : pull_tables()) pulled.insert(t.name);
    CHECK(order == pulled);
    CHECK_EQ(order.size(), sync_repo::purge_order().size());
}

TEST(table_refs_point_between_sync_tables_and_columns_exist) {
    for (const auto& ref : sync_repo::sync_table_refs()) {
        const TableSpec* child = find(pull_tables(), ref.child);
        const TableSpec* parent = find(pull_tables(), ref.parent);
        REQUIRE(child != nullptr);
        REQUIRE(parent != nullptr);
        REQUIRE(ref.child_columns.size() == ref.parent_columns.size());
        for (const auto& col : ref.child_columns) {
            bool common = col == "uuid" || col == "ledger_id";
            bool business = std::find(child->columns.begin(), child->columns.end(), col) != child->columns.end();
            CHECK(common || business);
        }
        for (const auto& col : ref.parent_columns) CHECK(col == "uuid" || col == "ledger_id");
    }
}

TEST(purge_order_deletes_children_before_parents) {
    const auto& order = sync_repo::purge_order();
    auto pos = [&](const std::string& name) {
        return std::find(order.begin(), order.end(), name) - order.begin();
    };
    for (const auto& ref : sync_repo::sync_table_refs()) {
        CHECK(pos(ref.child) < pos(ref.parent));
    }
}

TEST(every_uuid_column_of_sync_tables_has_a_ref) {
    // Бизнес-колонка *_uuid — ссылка на другую таблицу синка; забытая в
    // sync_table_refs() ссылка уронила бы DELETE на FK или унесла бы
    // каскадом живые строки.
    for (const auto& t : pull_tables()) {
        for (const auto& col : t.columns) {
            if (col.size() < 5 || col.substr(col.size() - 5) != "_uuid") continue;
            bool found = false;
            for (const auto& ref : sync_repo::sync_table_refs()) {
                if (ref.child != t.name) continue;
                if (std::find(ref.child_columns.begin(), ref.child_columns.end(), col) != ref.child_columns.end()) {
                    found = true;
                }
            }
            CHECK(found);
        }
    }
}

TEST(purge_statements_ledger_stream_cover_all_tables) {
    auto stmts = sync_repo::build_purge_statements(/*ledger_stream=*/true);
    CHECK_EQ(stmts.size(), sync_repo::purge_order().size());
    for (const auto& st : stmts) {
        CHECK(st.sql.find("p.ledger_id = $1") != std::string::npos);
        CHECK(st.sql.find("p.seq <= $2") != std::string::npos);
        CHECK(st.sql.find("p.deleted_at IS NOT NULL") != std::string::npos);
    }
}

TEST(purge_statements_account_checks_operations_and_operating) {
    auto stmts = sync_repo::build_purge_statements(/*ledger_stream=*/true);
    auto it = std::find_if(stmts.begin(), stmts.end(), [](const auto& s) { return s.table == "account"; });
    REQUIRE(it != stmts.end());
    CHECK(it->sql.find("c.acc_fr_uuid = p.uuid") != std::string::npos);
    CHECK(it->sql.find("c.acc_to_uuid = p.uuid") != std::string::npos);
    CHECK(it->sql.find("FROM account_operating c") != std::string::npos);
}

TEST(purge_statements_reference_stream_only_shared_tables) {
    auto stmts = sync_repo::build_purge_statements(/*ledger_stream=*/false);
    for (const auto& st : stmts) {
        const TableSpec* spec = find(pull_tables(), st.table);
        REQUIRE(spec != nullptr);
        CHECK(spec->scope == Scope::ReferenceOrLedger);
        CHECK(st.sql.find("p.ledger_id IS NULL") != std::string::npos);
        CHECK(st.sql.find("p.seq <= $1") != std::string::npos);
    }
    // icon держат и счета (ledger-only таблица): ссылки не фильтруются по
    // потоку.
    auto icon = std::find_if(stmts.begin(), stmts.end(), [](const auto& s) { return s.table == "icon"; });
    REQUIRE(icon != stmts.end());
    CHECK(icon->sql.find("FROM account c") != std::string::npos);
}

// --- Шаблоны операций (change sync-operation-templates) ---

namespace {

nlohmann::json template_row() {
    return nlohmann::json{{"uuid", "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa"}, {"name", "Аренда"},   {"comment", ""},
                          {"total_amount", "50000.00"},                     {"frequency", 2},      {"interval", 1},
                          {"week_days", 0},                                 {"start_date", "2026-12-01 09:00"},
                          {"end_date", nullptr}};
}

nlohmann::json template_step_row() {
    return nlohmann::json{{"uuid", "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb"},
                          {"template_uuid", "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa"},
                          {"num", 1},
                          {"acc_fr_uuid", "cccccccc-cccc-cccc-cccc-cccccccccccc"},
                          {"acc_to_uuid", "dddddddd-dddd-dddd-dddd-dddddddddddd"},
                          {"amount_mode", 2},
                          {"amount_value", nullptr},
                          {"comment", ""},
                          {"commission_of_num", nullptr}};
}

} // namespace

TEST(operation_template_columns_have_no_device_local_state) {
    // design D2: is_active и last_date — состояние устройства, на сервере их нет.
    const TableSpec* t = find(push_tables(), "operation_template");
    REQUIRE(t != nullptr);
    CHECK(t->columns == std::vector<std::string>({"name", "comment", "total_amount", "frequency", "interval",
                                                  "week_days", "start_date", "end_date"}));
    CHECK(t->numeric_columns == std::vector<std::string>({"total_amount"}));
    CHECK(sync_repo::optional_kind(*t, "total_amount") == sync_repo::OptionalKind::Decimal);
    CHECK(sync_repo::optional_kind(*t, "frequency") == sync_repo::OptionalKind::Integer);
    CHECK(sync_repo::optional_kind(*t, "start_date") == sync_repo::OptionalKind::Timestamp);
    CHECK(sync_repo::optional_kind(*t, "end_date") == sync_repo::OptionalKind::Date);
    for (const char* local : {"is_active", "last_date"}) {
        CHECK(std::find(t->columns.begin(), t->columns.end(), local) == t->columns.end());
    }
}

TEST(build_upsert_template_ignores_device_local_fields) {
    const TableSpec* t = find(push_tables(), "operation_template");
    REQUIRE(t != nullptr);
    auto row = template_row();
    row["is_active"] = true;
    row["last_date"] = "2026-12-01 09:00";
    auto q = sync_repo::build_upsert(*t, "ledger", "device", 7, row);
    CHECK(!has(q.insert_sql, "is_active"));
    CHECK(!has(q.insert_sql, "last_date"));
    CHECK(!has(q.update_set, "is_active"));
}

TEST(build_upsert_template_nullable_columns_go_through_nullif) {
    const TableSpec* t = find(push_tables(), "operation_template");
    REQUIRE(t != nullptr);
    auto row = template_row();
    row["frequency"] = nullptr; // шаблон без расписания
    row["start_date"] = nullptr;
    row["total_amount"] = nullptr;
    auto q = sync_repo::build_upsert(*t, "ledger", "device", 7, row);
    CHECK(has(q.insert_sql, "::numeric"));
    CHECK(has(q.insert_sql, "::integer"));
    CHECK(has(q.insert_sql, "::timestamp"));
    CHECK(has(q.insert_sql, "::date"));
    CHECK_EQ(invalid_row_detail(*t, row), std::string(""));
}

TEST(build_upsert_template_rejects_bad_values_naming_field) {
    const TableSpec* t = find(push_tables(), "operation_template");
    REQUIRE(t != nullptr);
    auto expect_bad = [&](const char* field, const nlohmann::json& value) {
        auto row = template_row();
        row[field] = value;
        CHECK(has(invalid_row_detail(*t, row), field));
    };
    expect_bad("frequency", 4);
    expect_bad("frequency", -1);
    expect_bad("frequency", "1");
    expect_bad("interval", 0);
    expect_bad("week_days", 128);
    expect_bad("week_days", -1);
    expect_bad("total_amount", 50000.5); // число вместо десятичной строки
    expect_bad("total_amount", "1e3");
    expect_bad("start_date", "2026-12-01");
    expect_bad("start_date", "2026-13-01 09:00");
    expect_bad("start_date", "2026-12-01 25:00");
    expect_bad("end_date", "завтра");
}

TEST(build_upsert_template_accepts_valid_variants) {
    const TableSpec* t = find(push_tables(), "operation_template");
    REQUIRE(t != nullptr);
    for (const char* start : {"2026-12-01 09:00", "2026-12-01T09:00", "2026-12-01 09:00:30"}) {
        auto row = template_row();
        row["start_date"] = start;
        CHECK_EQ(invalid_row_detail(*t, row), std::string(""));
    }
    auto weekly = template_row();
    weekly["frequency"] = 1;
    weekly["interval"] = 2;
    weekly["week_days"] = 5;
    weekly["end_date"] = "2027-01-31";
    CHECK_EQ(invalid_row_detail(*t, weekly), std::string(""));
}

TEST(build_upsert_template_step_validates_ranges) {
    const TableSpec* t = find(push_tables(), "operation_template_step");
    REQUIRE(t != nullptr);
    CHECK_EQ(invalid_row_detail(*t, template_step_row()), std::string(""));
    auto expect_bad = [&](const char* field, const nlohmann::json& value) {
        auto row = template_step_row();
        row[field] = value;
        CHECK(has(invalid_row_detail(*t, row), field));
    };
    expect_bad("num", 0);
    expect_bad("amount_mode", 3);
    expect_bad("amount_mode", -1);
    expect_bad("amount_value", 50); // число вместо десятичной строки
    expect_bad("commission_of_num", 0);

    auto self = template_step_row();
    self["num"] = 2;
    self["commission_of_num"] = 2;
    CHECK(has(invalid_row_detail(*t, self), "commission_of_num"));

    auto commission = template_step_row();
    commission["num"] = 2;
    commission["commission_of_num"] = 1;
    commission["amount_mode"] = 0;
    commission["amount_value"] = "50.00";
    CHECK_EQ(invalid_row_detail(*t, commission), std::string(""));
}

TEST(build_upsert_template_step_allows_equal_nums_under_different_uuids) {
    // design D7: сервер не держит уникальность num среди шагов шаблона.
    const TableSpec* t = find(push_tables(), "operation_template_step");
    REQUIRE(t != nullptr);
    auto q = sync_repo::build_upsert(*t, "ledger", "device", 7, template_step_row());
    CHECK(has(q.insert_sql, "ON CONFLICT (ledger_id, uuid)"));
    CHECK(!has(q.insert_sql, "ON CONFLICT (ledger_id, template_uuid"));
}

TEST(cascade_inputs_for_template_steps_collect_deleted_templates_and_live_steps) {
    nlohmann::json changes = {
        {"operation_template", nlohmann::json::array({nlohmann::json{{"uuid", "t1"}, {"deleted", true}},
                                                       nlohmann::json{{"uuid", "t2"}}})},
        {"operation_template_step",
         nlohmann::json::array({nlohmann::json{{"uuid", "s1"}}, nlohmann::json{{"uuid", "s2"}, {"deleted", true}}})},
    };
    auto in = sync_repo::cascade_inputs(changes, rule_for("operation_template_step"));
    CHECK(in.deleted_parents == std::vector<std::string>{"t1"});
    CHECK(in.live_children == std::vector<std::string>{"s1"});

    std::string sql = sync_repo::build_cascade_sql(rule_for("operation_template_step"));
    CHECK(sql_has(sql, "UPDATE operation_template_step c SET deleted_at = now()"));
    CHECK(sql_has(sql, "c.template_uuid = ANY($4::uuid[])"));
    CHECK(sql_has(sql, "FROM operation_template p"));
    // Удаление счёта шаги не гасит (design D5).
    CHECK(!sql_has(sql, "FROM account p"));
}

TEST(purge_keeps_account_tombstone_referenced_by_template_step) {
    auto stmts = sync_repo::build_purge_statements(/*ledger_stream=*/true);
    auto account = std::find_if(stmts.begin(), stmts.end(), [](const auto& s) { return s.table == "account"; });
    REQUIRE(account != stmts.end());
    CHECK(sql_has(account->sql, "FROM operation_template_step c"));
    CHECK(sql_has(account->sql, "c.acc_fr_uuid = p.uuid"));
    CHECK(sql_has(account->sql, "c.acc_to_uuid = p.uuid"));
    auto tpl = std::find_if(stmts.begin(), stmts.end(), [](const auto& s) { return s.table == "operation_template"; });
    REQUIRE(tpl != stmts.end());
    CHECK(sql_has(tpl->sql, "FROM operation_template_step c"));
}

// --- Предел длины десятичной строки против переполнения стека (issue #78) ---

TEST(build_upsert_rejects_overlong_decimal) {
    // Строка-сумма в тысячи цифр раньше доходила до std::regex в
    // is_decimal_string и переполняла стек процесса (DoS любым
    // аутентифицированным пользователем). Теперь длина режется ДО regex —
    // значение штатно отвергается как InvalidRow (→ 400 invalid_row).
    const TableSpec* spec = find(push_tables(), "operation_template_step");
    REQUIRE(spec != nullptr);
    nlohmann::json row = {
        {"uuid", "11111111-1111-1111-1111-111111111111"},
        {"template_uuid", "22222222-2222-2222-2222-222222222222"},
        {"num", 1},
        {"acc_fr_uuid", "33333333-3333-3333-3333-333333333333"},
        {"acc_to_uuid", "44444444-4444-4444-4444-444444444444"},
        {"amount_mode", 0},
        {"amount_value", std::string(5000, '9')},
        {"comment", ""},
    };
    bool invalid_row = false;
    try {
        (void)sync_repo::build_upsert(*spec, "led", "dev", 1, row);
    } catch (const sync_repo::InvalidRow&) {
        invalid_row = true;
    }
    CHECK(invalid_row);
}

TEST(build_upsert_accepts_normal_decimal) {
    // Обычная сумма тем же путём проходит — предел длины ничего живого не рубит.
    const TableSpec* spec = find(push_tables(), "operation_template_step");
    REQUIRE(spec != nullptr);
    nlohmann::json row = {
        {"uuid", "11111111-1111-1111-1111-111111111111"},
        {"template_uuid", "22222222-2222-2222-2222-222222222222"},
        {"num", 1},
        {"acc_fr_uuid", "33333333-3333-3333-3333-333333333333"},
        {"acc_to_uuid", "44444444-4444-4444-4444-444444444444"},
        {"amount_mode", 0},
        {"amount_value", "1500.00"},
        {"comment", ""},
    };
    bool invalid_row = false;
    try {
        (void)sync_repo::build_upsert(*spec, "led", "dev", 1, row);
    } catch (const sync_repo::InvalidRow&) {
        invalid_row = true;
    }
    CHECK(!invalid_row);
}
