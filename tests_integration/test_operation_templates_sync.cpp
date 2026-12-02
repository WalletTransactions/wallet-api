// Интеграционные тесты шаблонов операций в синке (change
// sync-operation-templates) против живого Postgres: push/pull двух новых
// таблиц, ссылки шага на счета, каскад удаления шаблона, независимость от
// мягкого удаления счёта, чистка tombstone и удаление аккаунта с шаблонами.
// Тот же приём, что у test_tombstone_retention.cpp: push_batch напрямую, без
// HTTP-слоя.
#include <string>

#include "account_deletion_repo.hpp"
#include "fixture.hpp"
#include "nlohmann/json.hpp"
#include "sync_repo.hpp"
#include "test_framework.hpp"
#include "util/uuid.hpp"

using nlohmann::json;

namespace {

json account_row(const std::string& uuid, const std::string& icon_uuid) {
    return json{{"uuid", uuid},          {"name", "Tpl " + uuid}, {"comment", ""},
                {"icon_uuid", icon_uuid}, {"is_archived", false},  {"system_kind", 0},
                {"kind", 0},              {"category_kind", 2}};
}

json template_row(const std::string& uuid) {
    return json{{"uuid", uuid},         {"name", "Аренда"},
                {"comment", "тест"},    {"total_amount", "50000.00"},
                {"frequency", 2},       {"interval", 1},
                {"week_days", 0},       {"start_date", "2026-12-01 09:00"},
                {"end_date", nullptr}};
}

json step_row(const std::string& uuid, const std::string& template_uuid, int num, const std::string& from,
              const std::string& to) {
    return json{{"uuid", uuid},          {"template_uuid", template_uuid},
                {"num", num},            {"acc_fr_uuid", from},
                {"acc_to_uuid", to},     {"amount_mode", 2},
                {"amount_value", nullptr}, {"comment", ""},
                {"commission_of_num", nullptr}};
}

json deleted(json row) {
    row["deleted"] = true;
    return row;
}

struct Pushed {
    int status;
    json body;
};

Pushed push_raw(db::Database& db, const std::string& ledger_id, const std::string& device_id,
                const json& changes) {
    auto outcome = sync_repo::push_batch(db, ledger_id, device_id, uuidgen::v4(), changes);
    return {outcome.http_status, json::parse(outcome.response_body)};
}

int64_t push(db::Database& db, const std::string& ledger_id, const std::string& device_id, const json& changes) {
    auto r = push_raw(db, ledger_id, device_id, changes);
    if (r.status != 200) throw std::runtime_error("push failed: " + r.body.dump());
    return r.body.at("seq").get<int64_t>();
}

// Строки таблицы из полного pull потока леджера по uuid.
json pulled(db::Database& db, const std::string& ledger_id, const std::string& table, const std::string& uuid) {
    auto result = sync_repo::pull_ledger_stream(db, ledger_id, 0, 1000);
    if (!result.changes.contains(table)) return nullptr;
    for (const auto& row : result.changes.at(table)) {
        if (row.at("uuid") == uuid) return row;
    }
    return nullptr;
}

bool row_exists(db::Database& db, const std::string& table, const std::string& uuid) {
    return !db.exec("SELECT 1 FROM " + table + " WHERE uuid = $1", {uuid}).rows.empty();
}

struct Setup {
    std::shared_ptr<db::Database> db;
    fixture::TestIdentity id;
    std::string icon, from, to, tpl, step;
};

// Два живых счёта, шаблон и один его шаг — одним батчем (заодно проверяет
// порядок применения: шаблон и шаг после account).
Setup make_setup() {
    Setup s;
    s.db = fixture::open();
    s.id = fixture::make_identity(*s.db);
    s.icon = fixture::make_reference_icon(*s.db);
    s.from = uuidgen::v4();
    s.to = uuidgen::v4();
    s.tpl = uuidgen::v4();
    s.step = uuidgen::v4();
    push(*s.db, s.id.ledger_id, s.id.device_id,
         {{"operation_template_step", json::array({step_row(s.step, s.tpl, 1, s.from, s.to)})},
          {"operation_template", json::array({template_row(s.tpl)})},
          {"account", json::array({account_row(s.from, s.icon), account_row(s.to, s.icon)})}});
    return s;
}

} // namespace

TEST(template_push_then_pull_round_trips_columns_without_device_state) {
    auto s = make_setup();
    auto t = pulled(*s.db, s.id.ledger_id, "operation_template", s.tpl);
    REQUIRE(!t.is_null());
    CHECK_EQ(t.at("name").get<std::string>(), std::string("Аренда"));
    // numeric — строкой, не числом (точность).
    REQUIRE(t.at("total_amount").is_string());
    CHECK_EQ(t.at("total_amount").get<std::string>(), std::string("50000.00000000"));
    CHECK_EQ(t.at("frequency").get<int>(), 2);
    CHECK(t.at("end_date").is_null());
    CHECK(t.at("start_date").get<std::string>().rfind("2026-12-01T09:00", 0) == 0);
    // is_active и last_date на сервере не живут.
    CHECK(!t.contains("is_active"));
    CHECK(!t.contains("last_date"));

    auto st = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    REQUIRE(!st.is_null());
    CHECK_EQ(st.at("num").get<int>(), 1);
    CHECK_EQ(st.at("amount_mode").get<int>(), 2);
    CHECK(st.at("amount_value").is_null());
    CHECK(st.at("commission_of_num").is_null());
    CHECK_EQ(st.at("acc_fr_uuid").get<std::string>(), s.from);
}

TEST(template_without_schedule_round_trips_nulls) {
    auto s = make_setup();
    auto row = template_row(s.tpl);
    row["frequency"] = nullptr;
    row["start_date"] = nullptr;
    row["total_amount"] = nullptr;
    push(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template", json::array({row})}});
    auto t = pulled(*s.db, s.id.ledger_id, "operation_template", s.tpl);
    REQUIRE(!t.is_null());
    CHECK(t.at("frequency").is_null());
    CHECK(t.at("start_date").is_null());
    CHECK(t.at("total_amount").is_null());
}

TEST(template_push_ignores_is_active_and_last_date) {
    auto s = make_setup();
    auto row = template_row(s.tpl);
    row["is_active"] = true;
    row["last_date"] = "2026-12-01 09:00";
    CHECK_EQ(push_raw(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template", json::array({row})}}).status,
             200);
}

TEST(step_with_missing_account_is_409_missing_reference_then_passes_after_account) {
    auto db = fixture::open();
    auto id = fixture::make_identity(*db);
    std::string icon = fixture::make_reference_icon(*db);
    std::string from = uuidgen::v4(), to = uuidgen::v4(), tpl = uuidgen::v4(), step = uuidgen::v4();

    auto first = push_raw(*db, id.ledger_id, id.device_id,
                          {{"operation_template", json::array({template_row(tpl)})},
                           {"operation_template_step", json::array({step_row(step, tpl, 1, from, to)})}});
    CHECK_EQ(first.status, 409);
    CHECK_EQ(first.body.at("error").get<std::string>(), std::string("missing_reference"));
    CHECK(first.body.contains("detail"));
    CHECK(!row_exists(*db, "operation_template", tpl)); // батч откатился целиком

    push(*db, id.ledger_id, id.device_id, {{"account", json::array({account_row(from, icon), account_row(to, icon)})}});
    CHECK_EQ(push_raw(*db, id.ledger_id, id.device_id,
                      {{"operation_template", json::array({template_row(tpl)})},
                       {"operation_template_step", json::array({step_row(step, tpl, 1, from, to)})}})
                 .status,
             200);
}

TEST(step_with_missing_template_is_409_missing_reference) {
    auto s = make_setup();
    auto r = push_raw(*s.db, s.id.ledger_id, s.id.device_id,
                      {{"operation_template_step",
                        json::array({step_row(uuidgen::v4(), uuidgen::v4(), 1, s.from, s.to)})}});
    CHECK_EQ(r.status, 409);
    CHECK_EQ(r.body.at("error").get<std::string>(), std::string("missing_reference"));
}

TEST(two_steps_with_equal_num_are_both_accepted) {
    auto s = make_setup();
    std::string other = uuidgen::v4();
    // Второе устройство независимо добавило шаг с тем же номером.
    CHECK_EQ(push_raw(*s.db, s.id.ledger_id, s.id.device_id,
                      {{"operation_template_step", json::array({step_row(other, s.tpl, 1, s.to, s.from)})}})
                 .status,
             200);
    CHECK(!pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step).is_null());
    CHECK(!pulled(*s.db, s.id.ledger_id, "operation_template_step", other).is_null());
}

TEST(invalid_template_and_step_rows_are_400_invalid_row) {
    auto s = make_setup();
    auto bad_tpl = template_row(s.tpl);
    bad_tpl["frequency"] = 9;
    auto a = push_raw(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template", json::array({bad_tpl})}});
    CHECK_EQ(a.status, 400);
    CHECK_EQ(a.body.at("error").get<std::string>(), std::string("invalid_row"));

    auto bad_step = step_row(s.step, s.tpl, 1, s.from, s.to);
    bad_step["amount_mode"] = 3;
    auto b = push_raw(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template_step", json::array({bad_step})}});
    CHECK_EQ(b.status, 400);
    CHECK_EQ(b.body.at("error").get<std::string>(), std::string("invalid_row"));
}

TEST(deleting_template_tombstones_its_steps_in_the_same_batch) {
    auto s = make_setup();
    int64_t seq = push(*s.db, s.id.ledger_id, s.id.device_id,
                       {{"operation_template", json::array({deleted(template_row(s.tpl))})}});
    auto t = pulled(*s.db, s.id.ledger_id, "operation_template", s.tpl);
    auto st = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    REQUIRE(!t.is_null());
    REQUIRE(!st.is_null());
    CHECK(!t.at("deleted_at").is_null());
    CHECK(!st.at("deleted_at").is_null());
    CHECK_EQ(st.at("seq").get<int64_t>(), seq);
}

TEST(live_step_after_template_deleted_is_stored_deleted) {
    auto s = make_setup();
    push(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template", json::array({deleted(template_row(s.tpl))})}});
    // Другое устройство прислало живой шаг уже удалённого шаблона.
    std::string late = uuidgen::v4();
    CHECK_EQ(push_raw(*s.db, s.id.ledger_id, s.id.device_id,
                      {{"operation_template_step", json::array({step_row(late, s.tpl, 2, s.from, s.to)})}})
                 .status,
             200);
    auto st = pulled(*s.db, s.id.ledger_id, "operation_template_step", late);
    REQUIRE(!st.is_null());
    CHECK(!st.at("deleted_at").is_null());
}

TEST(editing_template_does_not_touch_its_steps) {
    auto s = make_setup();
    auto before = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    auto row = template_row(s.tpl);
    row["name"] = "Аренда 2";
    push(*s.db, s.id.ledger_id, s.id.device_id, {{"operation_template", json::array({row})}});
    auto after = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    CHECK_EQ(after.at("seq").get<int64_t>(), before.at("seq").get<int64_t>());
    CHECK(after.at("deleted_at").is_null());
}

TEST(deleting_account_does_not_delete_step_or_template) {
    auto s = make_setup();
    auto before_step = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    auto before_tpl = pulled(*s.db, s.id.ledger_id, "operation_template", s.tpl);
    push(*s.db, s.id.ledger_id, s.id.device_id, {{"account", json::array({deleted(account_row(s.from, s.icon))})}});
    auto step = pulled(*s.db, s.id.ledger_id, "operation_template_step", s.step);
    auto tpl = pulled(*s.db, s.id.ledger_id, "operation_template", s.tpl);
    CHECK(step.at("deleted_at").is_null());
    CHECK(tpl.at("deleted_at").is_null());
    CHECK_EQ(step.at("seq").get<int64_t>(), before_step.at("seq").get<int64_t>());
    CHECK_EQ(tpl.at("seq").get<int64_t>(), before_tpl.at("seq").get<int64_t>());
}

TEST(purge_keeps_account_tombstone_referenced_by_step_and_removes_deleted_template) {
    auto s = make_setup();
    // Счёт «откуда» удалён, но на него ссылается живой шаг; шаблон второго
    // шага удалён целиком (шаблон и шаги — один проход, лист раньше корня).
    std::string tpl2 = uuidgen::v4(), step2 = uuidgen::v4();
    push(*s.db, s.id.ledger_id, s.id.device_id,
         {{"operation_template", json::array({template_row(tpl2)})},
          {"operation_template_step", json::array({step_row(step2, tpl2, 1, s.to, s.to)})}});
    push(*s.db, s.id.ledger_id, s.id.device_id,
         {{"operation_template", json::array({deleted(template_row(tpl2))})},
          {"account", json::array({deleted(account_row(s.from, s.icon))})}});
    int64_t horizon = push(*s.db, s.id.ledger_id, s.id.device_id, {{"account", json::array({account_row(s.to, s.icon)})}});

    sync_repo::purge_stream(*s.db, s.id.ledger_id, horizon);

    CHECK(!row_exists(*s.db, "operation_template", tpl2));
    CHECK(!row_exists(*s.db, "operation_template_step", step2));
    CHECK(row_exists(*s.db, "account", s.from)); // держит живой шаг
    CHECK(row_exists(*s.db, "operation_template", s.tpl));
    CHECK(row_exists(*s.db, "operation_template_step", s.step));
}

TEST(delete_own_account_wipes_ledger_with_templates) {
    auto s = make_setup();
    auto status = account_deletion_repo::delete_own_account(*s.db, s.id.user_id);
    REQUIRE(status == account_deletion_repo::DeleteStatus::kOk);
    CHECK(!row_exists(*s.db, "operation_template", s.tpl));
    CHECK(!row_exists(*s.db, "operation_template_step", s.step));
    CHECK(!row_exists(*s.db, "account", s.from));
}

TEST(wallet_reader_reads_but_never_writes_template_tables) {
    // design D8: права по умолчанию схемы (ALTER DEFAULT PRIVILEGES из 000002) —
    // чтение есть, записи нет.
    auto db = fixture::open();
    auto res = db->exec("SELECT has_table_privilege('wallet_reader', 'operation_template', 'SELECT')::text, "
                        "has_table_privilege('wallet_reader', 'operation_template_step', 'SELECT')::text, "
                        "has_table_privilege('wallet_reader', 'operation_template', 'INSERT')::text, "
                        "has_table_privilege('wallet_reader', 'operation_template_step', 'INSERT')::text");
    CHECK_EQ(res.rows.at(0).fields.at(0), std::string("true"));
    CHECK_EQ(res.rows.at(0).fields.at(1), std::string("true"));
    CHECK_EQ(res.rows.at(0).fields.at(2), std::string("false"));
    CHECK_EQ(res.rows.at(0).fields.at(3), std::string("false"));
}
