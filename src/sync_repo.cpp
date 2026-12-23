#include "sync_repo.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <regex>

#include "icon_upload.hpp"
#include "util/log.hpp"

using nlohmann::json;

namespace sync_repo {

const std::vector<TableSpec>& push_tables() {
    static const std::vector<TableSpec> tables = {
        {"account", Scope::LedgerOnly, {"name", "comment", "icon_uuid", "is_archived", "system_kind", "kind", "category_kind"}},
        {"account_operating", Scope::LedgerOnly, {"currency_uuid"}},
        // Признак капитального актива у кошелька (change capital-assets):
        // все три колонки обязательны — таблица новая, старых клиентов, что
        // слали бы её без поля, нет.
        {"account_asset", Scope::LedgerOnly, {"asset_type", "include_in_net_worth", "comment"}},
        // Контрагент долгов (change debts, design D1): icon_uuid необязательна
        // — контрагент без иконки (отсутствие и null — NULL в базе).
        {"counterparty", Scope::LedgerOnly, {"name", "comment", "icon_uuid", "is_archived"},
         {}, {}, {}, {}, "", {"icon_uuid"}, {{"icon_uuid", OptionalKind::Uuid}}},
        // Признак долгового кошелька (change debts, design D2/D3): due_date
        // необязательна — долг без срока.
        {"account_debt", Scope::LedgerOnly, {"counterparty_uuid", "comment", "due_date"},
         {}, {}, {}, {}, "", {"due_date"}, {{"due_date", OptionalKind::Date}}},
        {"operation", Scope::LedgerOnly,
         {"date", "acc_fr_uuid", "acc_to_uuid", "amount", "comment"}, {"amount"}},
        {"operation_link", Scope::LedgerOnly, {"main_uuid", "link_uuid", "type"}},
        // Шаблон операций (change sync-operation-templates, миграция 000047).
        // is_active и last_date — состояние устройства, колонок для них нет.
        // total_amount/frequency/start_date/end_date допускают NULL
        // (optional_columns): клиент шлёт их всегда, null — «нет значения».
        {"operation_template", Scope::LedgerOnly,
         {"name", "comment", "total_amount", "frequency", "interval", "week_days", "start_date", "end_date"},
         {"total_amount"}, {}, {}, {}, "",
         {"total_amount", "frequency", "start_date", "end_date"},
         {{"total_amount", OptionalKind::Decimal},
          {"frequency", OptionalKind::Integer},
          {"start_date", OptionalKind::Timestamp},
          {"end_date", OptionalKind::Date}}},
        {"operation_template_step", Scope::LedgerOnly,
         {"template_uuid", "num", "acc_fr_uuid", "acc_to_uuid", "amount_mode", "amount_value", "comment",
          "commission_of_num"},
         {"amount_value"}, {}, {}, {}, "",
         {"amount_value", "commission_of_num"},
         {{"amount_value", OptionalKind::Decimal}, {"commission_of_num", OptionalKind::Integer}}},
        // show_in_equivalent — необязательная (TableSpec::optional_columns):
        // телефоны до currency-ui-tweaks её не шлют и не должны получать 400.
        {"currency", Scope::ReferenceOrLedger,
         {"name", "iso_code", "icon_uuid", "symbol", "precision", "show_in_equivalent"},
         {}, {}, {}, {}, "", {"show_in_equivalent"}},
        {"currency_pair", Scope::ReferenceOrLedger,
         {"symbol", "base_currency_uuid", "quote_currency_uuid", "precision"}},
        // conflict_columns/conflict_where — см. TableSpec, почему именно у
        // этой таблицы конфликт резолвится по (ledger, пара, дата), а не по
        // uuid, как у всех остальных.
        {"currency_pair_rate", Scope::ReferenceOrLedger,
         {"currency_pair_uuid", "date", "rate"}, {"rate"}, {}, {"date"},
         {"ledger_id", "currency_pair_uuid", "date"},
         "ledger_id IS NOT NULL AND deleted_at IS NULL"},
        // Шаг маршрута пересчёта (change currency-conversion-routes, миграция
        // 000043): маршрут from -> to — цепочка строк с num 1..3, принадлежит
        // леджеру, общих маршрутов нет. Построчные проверки — validate_row()
        // (num, from <> to, is_reverse); целостность цепочки при push НЕ
        // проверяется — шаги могут приходить разными батчами.
        {"currency_conversion", Scope::LedgerOnly,
         {"from_currency_uuid", "to_currency_uuid", "num", "currency_pair_uuid", "is_reverse"}},
        // content_sha256 — hex-строка на границе протокола (см. TableSpec::
        // hex_columns и blob.hpp/README, "Иконки"); само содержимое сюда не
        // входит, только ссылка на уже загруженный blob.
        {"icon", Scope::ReferenceOrLedger,
         {"name", "content_sha256", "icon_type"}, {}, {"content_sha256"}},
    };
    return tables;
}

const std::vector<TableSpec>& pull_tables() {
    return push_tables();
}

namespace {

const TableSpec* find_spec(const std::vector<TableSpec>& tables, const std::string& name) {
    for (const auto& t : tables) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

// Порядок ПРИМЕНЕНИЯ push-батча — НЕ порядок push_tables() и уж тем более
// не порядок итерации `changes` (nlohmann::json — это std::map, ключи
// объекта отдаются в АЛФАВИТНОМ порядке, не в том, в котором их вставил
// клиент). Ссылающаяся строка (например, account.icon_uuid) обязана
// применяться ПОСЛЕ строки, на которую она ссылается — иначе FK-ошибка на
// batch, где клиент одним заходом создаёт несколько связанных сущностей
// (типичный случай: новая валюта + новый кошелёк в ней в одной офлайн-
// сессии). Реальная находка (2026-09-05, тест reports_repo, seed'ящий
// currency+account+account_operating одним батчем): "account_operating" <
// "currency" алфавитно — без этого списка INSERT в account_operating ушёл
// бы ДО currency и упал на 23503. Тот же порядок, что TABLE_ORDER на
// Android-клиенте (SyncEngine, применяет pull симметрично) — не совпадение,
// зависимости одни и те же в обе стороны. account_asset — сразу после
// account_operating: её FK смотрит на кошелёк, а не на account.
// counterparty, account_debt (change debts) — после account_asset:
// account_debt ссылается и на кошелёк, и на контрагента; у контрагента
// ссылка только на icon.
constexpr const char* kApplyOrder[] = {
    "icon", "currency", "currency_pair", "currency_pair_rate", "currency_conversion",
    "account", "account_operating", "account_asset", "counterparty", "account_debt",
    "operation", "operation_link", "operation_template", "operation_template_step",
};

// JSON -> текстовый параметр SQL. Суммы/курсы приходят СТРОКАМИ уже на
// уровне протокола (см. wallet-api/schema/README.md, "Деньги — numeric") —
// сюда они попадают через ветку is_string() как есть, без разбора
// в число и обратно (что и вернуло бы туда же погрешность двоичной
// дроби, ради которой на сервере вообще завели numeric).
std::string scalar_to_param(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "t" : "f";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned()) return std::to_string(v.get<unsigned long long>());
    // NULL/объект/массив на месте скалярной бизнес-колонки — конкретной
    // колонке об этом судить (NOT NULL constraint откажет сам, если поле
    // обязательно), здесь не диагностируем заранее.
    return v.dump();
}

bool contains(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

bool is_uuid(const std::string& s) {
    static const std::regex kUuid(
        "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    return std::regex_match(s, kUuid);
}

// Календарная дата строго "yyyy-MM-dd" — то, что Postgres примет как date без
// ошибки. Проверяется здесь, а не CAST'ом: неверное значение должно дать 400
// invalid_row с именем поля, а не 22007/22008 и 500.
bool is_iso_date(const std::string& s) {
    static const std::regex kDate("^([0-9]{4})-([0-9]{2})-([0-9]{2})$");
    std::smatch m;
    if (!std::regex_match(s, m, kDate)) return false;
    int year = std::stoi(m[1].str());
    int month = std::stoi(m[2].str());
    int day = std::stoi(m[3].str());
    if (year < 1 || month < 1 || month > 12 || day < 1) return false;
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    int max_day = kDays[month - 1] + (month == 2 && leap ? 1 : 0);
    return day <= max_day;
}

// Десятичная запись числа строкой ("1500.00", "50"): без экспоненты и пробелов.
bool is_decimal_string(const std::string& s) {
    // Длину режем ДО std::regex: шаблон ниже содержит неограниченный `[0-9]+`,
    // а libstdc++ исполняет std::regex рекурсивно — строка в десятки тысяч
    // цифр переполняет стек процесса (issue #78, DoS любым аутентифицированным
    // пользователем). Реальная сумма — единицы-десятки символов; значение
    // длиннее kMaxDecimalLen невалидно по сути, и отвергнуть его как
    // InvalidRow (см. вызов в build_upsert) безопаснее, чем скормить regex.
    // Прочие валидаторы формата (is_uuid/is_iso_date/is_local_timestamp)
    // используют счётные кванторы {n} — длина совпадения фиксирована, этой
    // защиты им не нужно.
    constexpr std::size_t kMaxDecimalLen = 64;
    if (s.size() > kMaxDecimalLen) return false;
    static const std::regex kDecimal("^-?[0-9]+(\\.[0-9]+)?$");
    return std::regex_match(s, kDecimal);
}

// Локальные дата и время без пояса: "yyyy-MM-dd HH:mm[:ss]" (разделитель —
// пробел или 'T'), как operation.date. Проверяется здесь, а не CAST'ом, чтобы
// неверное значение дало 400 invalid_row с именем поля, а не 500 от Postgres.
bool is_local_timestamp(const std::string& s) {
    static const std::regex kTime("^[0-9]{4}-[0-9]{2}-[0-9]{2}[ T]([01][0-9]|2[0-3]):[0-5][0-9](:[0-5][0-9])?$");
    return std::regex_match(s, kTime) && is_iso_date(s.substr(0, 10));
}

// Целое поле строки в диапазоне [lo, hi]; нет поля, не целое или вне диапазона
// — InvalidRow с именем поля.
long long require_int_in(const json& row, const char* col, long long lo, long long hi) {
    auto it = row.find(col);
    if (it == row.end() || !it->is_number_integer()) {
        throw InvalidRow{std::string(col) + ": ожидается целое число"};
    }
    long long v = it->get<long long>();
    if (v < lo || v > hi) {
        throw InvalidRow{std::string(col) + ": значение вне допустимого набора"};
    }
    return v;
}

// Построчные проверки, которые нужны ДО SQL, чтобы 400 invalid_row называл
// поле, а не ограничение базы (23514 тоже даёт 400, но с именем CHECK).
// Шаг маршрута пересчёта: num целое 1…3, булев is_reverse, from и to различны.
// Шаблон операций: frequency 0…3, interval ≥ 1, week_days 0…127. Шаг шаблона:
// num ≥ 1, amount_mode 0…2, commission_of_num ≥ 1 и не равен num. Остальные
// колонки проверяет сама база (FK → 409 missing_reference).
void validate_row(const TableSpec& spec, const json& row) {
    constexpr long long kMax = 2147483647LL;
    if (spec.name == "operation_template") {
        auto frequency = row.find("frequency");
        if (frequency != row.end() && !frequency->is_null()) require_int_in(row, "frequency", 0, 3);
        require_int_in(row, "interval", 1, kMax);
        require_int_in(row, "week_days", 0, 127);
        return;
    }
    if (spec.name == "operation_template_step") {
        long long num = require_int_in(row, "num", 1, kMax);
        require_int_in(row, "amount_mode", 0, 2);
        auto commission = row.find("commission_of_num");
        if (commission != row.end() && !commission->is_null()) {
            long long of = require_int_in(row, "commission_of_num", 1, kMax);
            if (of == num) throw InvalidRow{"commission_of_num: не может совпадать с num"};
        }
        return;
    }
    if (spec.name != "currency_conversion") return;

    auto num = row.find("num");
    if (num == row.end() || !num->is_number_integer() || num->get<long long>() < 1 || num->get<long long>() > 3) {
        throw InvalidRow{"num: ожидается целое число от 1 до 3"};
    }
    auto is_reverse = row.find("is_reverse");
    if (is_reverse == row.end() || !is_reverse->is_boolean()) {
        throw InvalidRow{"is_reverse: ожидается boolean"};
    }
    auto from = row.find("from_currency_uuid");
    auto to = row.find("to_currency_uuid");
    if (from != row.end() && to != row.end() && from->is_string() && to->is_string() &&
        from->get<std::string>() == to->get<std::string>()) {
        throw InvalidRow{"from_currency_uuid и to_currency_uuid не должны совпадать"};
    }
}

} // namespace

OptionalKind optional_kind(const TableSpec& spec, const std::string& col) {
    for (const auto& [name, kind] : spec.optional_kinds) {
        if (name == col) return kind;
    }
    return OptionalKind::Boolean;
}

const std::vector<std::string>& apply_order() {
    static const std::vector<std::string> order(std::begin(kApplyOrder), std::end(kApplyOrder));
    return order;
}

// Один INSERT ... ON CONFLICT ... DO UPDATE на строку, колонки и их порядок
// — из TableSpec. ledger_id всегда АУТЕНТИФИЦИРОВАННЫЙ (параметр функции), а
// не из тела запроса — клиент не может писать ни чужой леджер, ни (для
// ReferenceOrLedger-таблиц) общую (ledger_id IS NULL) строку, см.
// sync_repo.hpp.
UpsertSql build_upsert(const TableSpec& spec, const std::string& ledger_id, const std::string& device_id,
                       int64_t seq, const json& row) {
    std::string row_uuid = row.at("uuid").get<std::string>();
    bool deleted = row.value("deleted", false);
    validate_row(spec, row);

    std::vector<std::string> params = {ledger_id, row_uuid, std::to_string(seq), device_id,
                                        deleted ? "t" : "f"};

    std::string columns_sql = "ledger_id, uuid, seq, updated_by, deleted_at";
    // $5 — контекст CASE WHEN делает из текстового "t"/"f" boolean; now() —
    // время СЕРВЕРА в момент применения батча, не то, что мог прислать клиент
    // (deleted_at — только диагностика, см. README wallet-api/schema, "Даты").
    std::string values_sql = "$1, $2, $3, $4, CASE WHEN $5 THEN now() ELSE NULL END";
    // uuid = EXCLUDED.uuid — нужно ТОЛЬКО когда конфликт резолвится по
    // conflict_columns (естественный ключ, не uuid, см. TableSpec):
    // конфликтующая строка тогда физически другая (её uuid ещё не совпадал с
    // присланным), и именно последний push должен победить целиком, включая
    // uuid. При обычном конфликте по uuid это было бы самоприсвоением того
    // же значения — не вредно, но и не нужно, поэтому строка добавляется
    // только в этой ветке.
    std::string update_sql = spec.conflict_columns.empty() ? "" : "uuid = EXCLUDED.uuid, ";
    update_sql += "seq = EXCLUDED.seq, updated_by = EXCLUDED.updated_by, "
                  "deleted_at = EXCLUDED.deleted_at";

    // Для uuid-обновления ниже (см. после цикла) — та же логика, что update_sql,
    // но БЕЗ пропуска колонок естественного ключа: там WHERE идёт по uuid, не по
    // (conflict_columns), так что currency_pair_uuid/date самоприсвоением не
    // являются и им реально есть куда меняться (см. ниже).
    std::string update_by_uuid_sql = "ledger_id = $1, seq = $3, updated_by = $4, "
                                      "deleted_at = CASE WHEN $5 THEN now() ELSE NULL END";

    int idx = 6;
    for (const auto& col : spec.columns) {
        // Необязательная колонка без ключа — вне INSERT (DEFAULT таблицы) и
        // вне обоих SET (прежнее значение), см. TableSpec::optional_columns.
        // Колонка с NULL (Date/Uuid, change debts): db.hpp передаёт параметры
        // только текстом, без NULL, поэтому JSON null едет пустой строкой, а
        // NULLIF(...)::тип превращает её в NULL на границе SQL; непустая строка
        // к этому моменту уже проверена по формату.
        std::string nullable_cast;
        bool is_null = false;
        if (contains(spec.optional_columns, col)) {
            auto it = row.find(col);
            if (it == row.end()) continue;
            switch (optional_kind(spec, col)) {
            case OptionalKind::Boolean:
                if (!it->is_boolean()) throw InvalidRow{col + ": ожидается boolean"};
                break;
            case OptionalKind::Date:
                if (!it->is_null() && !(it->is_string() && is_iso_date(it->get<std::string>()))) {
                    throw InvalidRow{col + ": ожидается дата yyyy-MM-dd или null"};
                }
                nullable_cast = "date";
                is_null = it->is_null();
                break;
            case OptionalKind::Uuid:
                if (!it->is_null() && !(it->is_string() && is_uuid(it->get<std::string>()))) {
                    throw InvalidRow{col + ": ожидается uuid или null"};
                }
                nullable_cast = "uuid";
                is_null = it->is_null();
                break;
            case OptionalKind::Decimal:
                if (!it->is_null() && !(it->is_string() && is_decimal_string(it->get<std::string>()))) {
                    throw InvalidRow{col + ": ожидается десятичная строка или null"};
                }
                nullable_cast = "numeric";
                is_null = it->is_null();
                break;
            case OptionalKind::Integer:
                if (!it->is_null() && !it->is_number_integer()) {
                    throw InvalidRow{col + ": ожидается целое число или null"};
                }
                nullable_cast = "integer";
                is_null = it->is_null();
                break;
            case OptionalKind::Timestamp:
                if (!it->is_null() && !(it->is_string() && is_local_timestamp(it->get<std::string>()))) {
                    throw InvalidRow{col + ": ожидается дата и время yyyy-MM-dd HH:mm или null"};
                }
                nullable_cast = "timestamp";
                is_null = it->is_null();
                break;
            }
        }
        bool is_hex = contains(spec.hex_columns, col);
        bool is_date_only = contains(spec.date_only_columns, col);
        std::string placeholder = "$" + std::to_string(idx++);
        columns_sql += ", " + col;
        // hex_columns — bytea, клиент присылает hex-строку (см. TableSpec::
        // hex_columns) — decode(...,'hex') превращает её обратно в байты на
        // границе SQL; params всё равно остаётся текстовым (см. db.hpp,
        // почему сырые байты параметром передавать нельзя).
        std::string value_expr = is_hex ? "decode(" + placeholder + ",'hex')" : placeholder;
        if (!nullable_cast.empty()) value_expr = "NULLIF(" + placeholder + ", '')::" + nullable_cast;
        values_sql += ", " + value_expr;
        // Колонка естественного ключа (conflict_columns) — она же арбитр
        // ON CONFLICT, ей и так гарантированно равны NEW/EXCLUDED в момент
        // конфликта; включать её в SET было бы самоприсвоением того же
        // значения (не вредно, но незачем).
        bool is_conflict_key = contains(spec.conflict_columns, col);
        if (!is_conflict_key) update_sql += ", " + col + " = EXCLUDED." + col;
        update_by_uuid_sql += ", " + col + " = " + value_expr;
        std::string param = is_null ? std::string{} : scalar_to_param(row.at(col));
        // date_only_columns — обрезаем ЯВНО до "yyyy-MM-dd" (10 символов),
        // не полагаясь на неявный CAST text->date (см. TableSpec::
        // date_only_columns, почему): клиент прислал что-то с временем — тот
        // же батч не должен создать вторую строку на ту же (ledger,
        // currency_pair, дата) только из-за разного времени в хвосте строки.
        if (is_date_only && param.size() > 10) param.resize(10);
        params.push_back(std::move(param));
    }

    std::string conflict_target;
    if (!spec.conflict_columns.empty()) {
        // Естественный ключ вместо uuid (см. TableSpec::conflict_columns) —
        // сегодня только currency_pair_rate. conflict_where — предикат
        // частичного индекса-арбитра, СИНТАКСИЧЕСКИ как есть в его DDL
        // (Postgres требует точного совпадения текста, иначе индекс не
        // примет роль arbiter).
        conflict_target = "(";
        for (size_t i = 0; i < spec.conflict_columns.size(); ++i) {
            if (i > 0) conflict_target += ", ";
            conflict_target += spec.conflict_columns[i];
        }
        conflict_target += ")";
        if (!spec.conflict_where.empty()) conflict_target += " WHERE " + spec.conflict_where;
    } else {
        conflict_target = spec.scope == Scope::LedgerOnly ? "(ledger_id, uuid)" : "(uuid)";
    }
    // Конфликт по голому uuid (ReferenceOrLedger без conflict_columns) находит
    // строку любого владельца — в том числе общую (ledger_id IS NULL) или чужого
    // леджера. Без условия ниже UPDATE перезаписывал её и ставил seq из потока
    // ЭТОГО леджера, а ledger_id не менял: общая иконка получала seq = 21 при
    // голове потока справочников 14, и каждый pull после этого видел курсор
    // «впереди головы» и сбрасывал поток (реальный случай 2026-10-10: телефон
    // вернул скачанные общие иконки обратно push'ем). Чужую строку не трогаем
    // вовсе — общие справочники пишет только сервер.
    if (spec.scope == Scope::ReferenceOrLedger && spec.conflict_columns.empty()) {
        update_sql += " WHERE " + spec.name + ".ledger_id = EXCLUDED.ledger_id";
    }

    UpsertSql out;
    out.insert_sql = "INSERT INTO " + spec.name + " (" + columns_sql + ") VALUES (" + values_sql +
                     ") ON CONFLICT " + conflict_target;
    out.update_set = std::move(update_sql);
    out.update_by_uuid_set = std::move(update_by_uuid_sql);
    out.params = std::move(params);
    return out;
}

namespace {

// Строка с таким uuid у леджера уже есть, а режим — только создание
// (PushMode::CreateOperationsOnly). Ловится в push_batch, транзакция
// откатывается деструктором.
struct RowExists {
    std::string table;
    std::string uuid;
};

void upsert_row(db::Database::Transaction& tx, const TableSpec& spec, const std::string& ledger_id,
                const std::string& device_id, int64_t seq, const json& row, bool create_only) {
    UpsertSql q = build_upsert(spec, ledger_id, device_id, seq, row);
    std::string row_uuid = q.params.at(1);

    if (!spec.conflict_columns.empty()) {
        // Естественный ключ арбитрирует ON CONFLICT ниже (см. TableSpec::
        // conflict_columns) — но конфликтующая строка с ЭТИМ ЖЕ uuid бывает вне
        // предиката её частичного индекса-арбитра (conflict_where), например уже
        // мягко удалена: тогда ON CONFLICT её не видит, и голый INSERT падает
        // прямо на PRIMARY KEY (реальный кейс — Android-клиент "оживляет" мягко
        // удалённый курс под тем же uuid, см. Android WalletFillData.
        // InsertCurrencyPairRate, комментарий про 2026-09-11). Поэтому сначала
        // пробуем обновить НАПРЯМУЮ по uuid — этому не мешает никакой частичный
        // предикат, виден любой существующий uuid; если строка нашлась, готово,
        // ON CONFLICT ниже не понадобится.
        // AND ledger_id = $1 — не даёт чужому леджеру перехватить строку чужим
        // же push'ем с угаданным/переиспользованным uuid (тот же довод, что для
        // ledger_id всегда АУТЕНТИФИЦИРОВАННЫЙ в шапке функции): без этого условия
        // update ушёл бы по любому совпадению uuid, невзирая на владельца строки.
        auto revived = tx.exec("UPDATE " + spec.name + " SET " + q.update_by_uuid_set +
                                    " WHERE uuid = $2 AND ledger_id = $1 RETURNING uuid",
                                q.params);
        if (!revived.rows.empty()) return;
    }

    if (create_only) {
        // Существующую строку не трогаем вовсе; пустой RETURNING — она была.
        auto inserted = tx.exec(q.insert_sql + " DO NOTHING RETURNING uuid", q.params);
        if (inserted.rows.empty()) throw RowExists{spec.name, row_uuid};
        return;
    }
    // update_set уже несёт guard «чужую/общую строку не трогаем» (см. build_upsert).
    auto applied = tx.exec(q.insert_sql + " DO UPDATE SET " + q.update_set + " RETURNING uuid", q.params);
    if (applied.rows.empty()) {
        applog::warn("push row skipped: uuid belongs to a shared or foreign row",
                     {{"event", "sync_push_foreign_row_skipped"}, {"table", spec.name}, {"uuid", row_uuid}});
    }
}

// Уникальное имя среди живых строк леджера: таблица, её индекс и выражение
// нормализации — ТО ЖЕ, что в DDL индекса (иначе «кафе» против выжившей «Кафе»
// упало бы на индексе, а диагностика не нашла бы existing_uuid). Шаблон
// применяется дважды: к колонке name и к параметру $2.
struct UniqueName {
    const char* table;
    const char* index;
    const char* normalize; // printf-подобный шаблон с %s вместо имени
};

constexpr UniqueName kUniqueNames[] = {
    // 000024: без учёта регистра, «ё» = «е».
    {"account", "uq_account_name", "lower(translate(%s, 'Ёё', 'Ее'))"},
    // 000036 (change debts): то же плюс пробелы по краям.
    {"counterparty", "uq_counterparty_name", "lower(btrim(translate(%s, 'Ёё', 'Ее')))"},
};

std::string normalized(const char* pattern, const std::string& arg) {
    std::string out = pattern;
    auto pos = out.find("%s");
    return out.replace(pos, 2, arg);
}

// Пересчитывает конфликты дублирующегося имени заново, читая живую базу (а не
// сохраняя результат неудачной попытки) — см. sync_repo.hpp, PushOutcome,
// почему конфликт не кэшируется по batch_id.
std::vector<Conflict> diagnose_name_conflicts(db::Database& db, const std::string& ledger_id,
                                              const json& changes, const UniqueName& unique) {
    std::vector<Conflict> conflicts;
    if (!changes.contains(unique.table) || !changes.at(unique.table).is_array()) return conflicts;

    std::string sql = std::string("SELECT uuid FROM ") + unique.table + " WHERE ledger_id = $1 AND " +
                      normalized(unique.normalize, "name") + " = " + normalized(unique.normalize, "$2") +
                      " AND deleted_at IS NULL AND uuid <> $3";
    for (const auto& row : changes.at(unique.table)) {
        if (!row.contains("uuid") || !row.contains("name")) continue;
        std::string uuid = row.at("uuid").get<std::string>();
        std::string name = row.at("name").get<std::string>();
        auto res = db.exec(sql, {ledger_id, name, uuid});
        if (!res.rows.empty()) {
            conflicts.push_back(Conflict{unique.table, "duplicate_name", uuid, res.rows[0].fields.at(0)});
        }
    }
    return conflicts;
}

// Удалённый батчем контрагент, у которого остался живой долг (см.
// counterparty_in_use_sql). Ловится в push_batch, транзакция откатывается.
struct CounterpartyInUse {
    std::string uuid;
};

// Разбирает foreign_key_violation (23503) в машиночитаемую пару "какой
// таблицы не хватает / какого uuid" — реальный инцидент 2026-09-13 (см.
// javadoc push_batch, missing_reference): клиент прислал currency_pair
// раньше своей currency (та сама на клиенте оказалась НЕ dirty — protocol-
// уровневой странности тут нет, но раз push всё равно падает, ответ обязан
// нести достаточно, чтобы клиент САМ починился, не разбирая текст ошибки).
// Раньше 409 нёс только человекочитаемый e.what() — клиент не мог понять,
// какую свою строку домести до сервера, и падал насовсем (см. Android
// SyncEngine.PushRejectedException, комментарий "не самовосстанавливающийся").
//
// Формат PG_DIAG_MESSAGE_DETAIL для этого sqlstate Postgres не документирует
// как API, но он давно стабилен и это буквально тот текст, что показал
// реальный инцидент: `Key (col)=(val) is not present in table "tbl".`
// Именно поэтому таблица здесь — REFERENCED (например, "currency"), а не та,
// в которую шёл INSERT (например, "currency_pair", она и так известна
// вызывающему коду — см. TableSpec::name в upsert_row).
struct MissingReference {
    std::string table; // таблица, в которой не нашлась строка
    std::string uuid;
};

std::optional<MissingReference> parse_missing_reference(const std::string& detail) {
    // Delimiter "re" (не голое R"(...)") — сам паттерн содержит `)"` (конец
    // `table "([^"]+)"`), что оборвало бы обычный raw string ровно там же.
    static const std::regex kPattern(
        R"re(\(([^()]+)\)\s*=\s*\(([^()]+)\)\s+is not present in table "([^"]+)")re");
    std::smatch m;
    if (!std::regex_search(detail, m, kPattern)) return std::nullopt;
    // Составной FK (например, fk_operation_acc_fr — (ledger_id, acc_fr_uuid))
    // даёт список колонок через запятую в m[1] — тогда m[2] это "<ledger>,
    // <uuid>", не голый uuid, и клиенту нечего с этим сделать тем же путём,
    // что с одноколоночным FK. Осознанно не разбираем этот случай —
    // остаётся непрозрачный 409, как было (см. вызывающий код ниже).
    if (m[1].str().find(',') != std::string::npos) return std::nullopt;
    return MissingReference{m[3].str(), m[2].str()};
}

} // namespace

std::string create_only_violation(const json& changes) {
    if (!changes.is_object()) return "only_operation";
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        if (it.key() != "operation" || !it.value().is_array()) return "only_operation";
        for (const auto& row : it.value()) {
            if (!row.is_object()) return "only_operation";
            auto deleted = row.find("deleted");
            if (deleted != row.end() && !(deleted->is_boolean() && !deleted->get<bool>())) {
                return "delete_not_allowed";
            }
        }
    }
    return {};
}

const std::vector<CascadeRule>& cascade_rules() {
    // Родитель здесь — та же ссылка, что в sync_table_refs() (юнит-тест сверяет):
    // связь держится за обе операции, актив — за кошелёк (account_operating) и
    // за сам счёт (тот же uuid; «Удалить данные» на телефоне снимает оба).
    // account_debt (change debts) — тем же правилом, что актив: мягкое
    // удаление кошелька гасит его признак долга.
    static const std::vector<CascadeRule> rules = {
        {"operation_link", {{"operation", "main_uuid"}, {"operation", "link_uuid"}}},
        {"account_asset", {{"account_operating", "uuid"}, {"account", "uuid"}}},
        {"account_debt", {{"account_operating", "uuid"}, {"account", "uuid"}}},
        // sync-operation-templates, design D6: удаление шаблона гасит его шаги
        // (мягкое удаление счёта шаг не трогает — шаблон показывается серым).
        {"operation_template_step", {{"operation_template", "template_uuid"}}},
    };
    return rules;
}

std::string counterparty_in_use_sql() {
    return "SELECT c.uuid FROM counterparty c "
           "WHERE c.ledger_id = $1 AND c.uuid = ANY($2::uuid[]) AND c.deleted_at IS NOT NULL "
           "AND EXISTS (SELECT 1 FROM account_debt d WHERE d.ledger_id = c.ledger_id "
           "AND d.counterparty_uuid = c.uuid AND d.deleted_at IS NULL) "
           "ORDER BY c.uuid";
}

namespace {

void collect_uuids(const json& changes, const std::string& table, bool want_deleted,
                   std::vector<std::string>& dst) {
    auto it = changes.find(table);
    if (it == changes.end() || !it->is_array()) return;
    for (const auto& row : *it) {
        if (!row.is_object()) continue;
        auto uuid = row.find("uuid");
        if (uuid == row.end() || !uuid->is_string()) continue;
        // Не-булево "deleted" не бросает здесь: такую строку отвергнет сам
        // upsert (400 invalid_row), до каскада дело не дойдёт.
        auto flag = row.find("deleted");
        bool deleted = flag != row.end() && flag->is_boolean() && flag->get<bool>();
        if (deleted != want_deleted) continue;
        std::string value = uuid->get<std::string>();
        if (!contains(dst, value)) dst.push_back(std::move(value));
    }
}

} // namespace

CascadeInputs cascade_inputs(const json& changes, const CascadeRule& rule) {
    CascadeInputs out;
    if (!changes.is_object()) return out;
    std::vector<std::string> seen_tables;
    for (const auto& parent : rule.parents) {
        if (contains(seen_tables, parent.table)) continue; // operation дважды — один проход
        seen_tables.push_back(parent.table);
        collect_uuids(changes, parent.table, /*want_deleted=*/true, out.deleted_parents);
    }
    collect_uuids(changes, rule.child, /*want_deleted=*/false, out.live_children);
    return out;
}

std::vector<std::string> deleted_uuids(const json& changes, const std::string& table) {
    std::vector<std::string> out;
    if (!changes.is_object()) return out;
    collect_uuids(changes, table, /*want_deleted=*/true, out);
    return out;
}

std::string build_cascade_sql(const CascadeRule& rule) {
    // Кандидаты — только строки, которых касается батч: дети удалённых им
    // родителей и дети, присланные им живыми. Стоимость push не растёт с
    // размером леджера (индексы по ledger_id + колонке ссылки есть у обеих таблиц).
    std::vector<std::string> columns;
    for (const auto& p : rule.parents) {
        if (!contains(columns, p.child_column)) columns.push_back(p.child_column);
    }
    std::string touched;
    for (const auto& col : columns) touched += "c." + col + " = ANY($4::uuid[]) OR ";
    touched += "c.uuid = ANY($5::uuid[])";

    std::string dead_parent;
    for (const auto& p : rule.parents) {
        if (!dead_parent.empty()) dead_parent += " OR ";
        dead_parent += "EXISTS (SELECT 1 FROM " + p.table + " p WHERE p.ledger_id = c.ledger_id AND p.uuid = c." +
                       p.child_column + " AND p.deleted_at IS NOT NULL)";
    }
    return "UPDATE " + rule.child + " c SET deleted_at = now(), seq = $2, updated_by = $3 "
           "WHERE c.ledger_id = $1 AND c.deleted_at IS NULL AND (" + touched + ") AND (" + dead_parent +
           ") RETURNING 1";
}

std::string pg_array_literal(const std::vector<std::string>& values) {
    std::string out = "{";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0) out += ",";
        out += values[i];
    }
    return out + "}";
}

namespace {

// Правила cascade_rules() — после всех upsert батча, в его транзакции, с его
// seq и устройством: tombstone ребёнка едет в pull той же страницей, что и
// удаление родителя. Без этого живые связи удалённых операций и активы
// удалённых кошельков копились бы вечно, а телефон, вычистивший у себя
// удалённых родителей, на каждом pull с нуля откладывал бы их как «строки без
// родителя». uuid в литералах уже прошли upsert этого же батча — значит,
// валидны для ::uuid[].
void tombstone_children_of_deleted_parents(db::Database::Transaction& tx, const std::string& ledger_id,
                                           const std::string& device_id, int64_t seq, const json& changes) {
    for (const auto& rule : cascade_rules()) {
        auto inputs = cascade_inputs(changes, rule);
        if (inputs.empty()) continue;
        auto res = tx.exec(build_cascade_sql(rule),
                           {ledger_id, std::to_string(seq), device_id, pg_array_literal(inputs.deleted_parents),
                            pg_array_literal(inputs.live_children)});
        if (!res.rows.empty()) {
            applog::info("children of deleted rows tombstoned",
                         {{"event", "sync_push_cascade"},
                          {"table", rule.child},
                          {"ledger_id", ledger_id},
                          {"seq", seq},
                          {"rows", static_cast<int64_t>(res.rows.size())}});
        }
    }
}

// Последний шаг транзакции батча (change debts, design D4): после upsert и
// каскада — когда долги, снятые этим же батчем (прямо или удалением
// кошелька), уже мертвы. uuid уже прошли upsert батча — валидны для ::uuid[].
void reject_counterparties_in_use(db::Database::Transaction& tx, const std::string& ledger_id,
                                  const json& changes) {
    auto deleted = deleted_uuids(changes, "counterparty");
    if (deleted.empty()) return;
    auto res = tx.exec(counterparty_in_use_sql(), {ledger_id, pg_array_literal(deleted)});
    if (!res.rows.empty()) throw CounterpartyInUse{res.rows.at(0).fields.at(0)};
}

} // namespace

json success_response(int64_t seq, const std::vector<std::string>& icons_rejected) {
    json out = {{"seq", seq}, {"conflicts", json::array()}};
    if (!icons_rejected.empty()) {
        out["icons_rejected"] = {{"error", icon_upload::kDisabledError}, {"uuids", icons_rejected}};
    }
    return out;
}

PushOutcome push_batch(db::Database& db, const std::string& ledger_id, const std::string& device_id,
                        const std::string& batch_id, const json& changes, PushMode mode,
                        const std::vector<std::string>& icons_rejected) {
    const bool create_only = mode == PushMode::CreateOperationsOnly;
    // Идемпотентность — отдельный, обычный (не в транзакции батча) запрос:
    // конфликты сюда никогда не попадают (см. ниже), поэтому найденная
    // запись — всегда исход успешного применения, отдаём её текст как есть.
    auto existing = db.exec("SELECT response FROM sync_push_batch WHERE batch_id = $1", {batch_id});
    if (!existing.rows.empty()) {
        return PushOutcome{200, existing.rows[0].fields.at(0)};
    }
    if (create_only) {
        std::string violation = create_only_violation(changes);
        if (!violation.empty()) return PushOutcome{403, json{{"error", violation}}.dump()};
    }

    try {
        auto tx = db.begin_transaction();
        auto seq_res = tx.exec("SELECT next_seq($1)", {ledger_id});
        int64_t seq = std::stoll(seq_res.rows.at(0).fields.at(0));

        // kApplyOrder, не changes.begin()/end() — см. её комментарий выше.
        for (const char* table_name : kApplyOrder) {
            if (!changes.contains(table_name)) continue;
            const json& value = changes.at(table_name);
            const TableSpec* spec = find_spec(push_tables(), table_name);
            // Неизвестное имя таблицы — клиент может быть новее сервера
            // (прислал сущность, которую этот релиз ещё не знает); игнор,
            // не 400 — иначе апгрейд протокола ломал бы старые сервера.
            if (spec == nullptr || !value.is_array()) continue;
            for (const auto& row : value) upsert_row(tx, *spec, ledger_id, device_id, seq, row, create_only);
        }
        // После всех upsert: и удаление родителя, и живой ребёнок могли прийти
        // этим же батчем. Бот (create_only) не удаляет и шлёт только operation.
        if (!create_only) tombstone_children_of_deleted_parents(tx, ledger_id, device_id, seq, changes);
        if (!create_only) reject_counterparties_in_use(tx, ledger_id, changes);

        // icons_rejected входит в response_text — повтор batch_id отдаст тот же ответ.
        std::string response_text = success_response(seq, icons_rejected).dump();
        // В ТОЙ ЖЕ транзакции, что и сами данные (не отдельным db.exec()
        // после tx.commit() — раньше было так, и это был самозаклин: tx
        // ещё жива на этой строке и держит mutex_ соединения до конца своей
        // области видимости, а db.exec() пытается взять тот же mutex_
        // заново, неповторно входимый std::mutex просто ждёт сам себя
        // навсегда). Заодно и правильнее по сути: если процесс упадёт между
        // применением данных и записью факта идемпотентности, отдельная
        // транзакция оставила бы окно, где повтор того же batch_id снова
        // применил бы уже применённые изменения.
        tx.exec("INSERT INTO sync_push_batch (batch_id, device_id, ledger_id, seq, response) "
                "VALUES ($1, $2, $3, $4, $5)",
                {batch_id, device_id, ledger_id, std::to_string(seq), response_text});

        tx.commit();

        return PushOutcome{200, response_text};
    } catch (const RowExists& e) {
        // Только в PushMode::CreateOperationsOnly: правка существующей
        // операции этим токеном запрещена (TODO_telegram_tokens.md, «Скоупы»).
        return PushOutcome{403, json{{"error", "operation_exists"}, {"table", e.table}, {"uuid", e.uuid}}.dump()};
    } catch (const CounterpartyInUse& e) {
        // Контрагент удалён батчем, а живой долг на него остался (change
        // debts, design D4) — батч откачен целиком. table/uuid — та же пара,
        // что у missing_reference: какую строку клиент должен разрешить
        // (переклеить долги на выжившего контрагента или вернуть ему жизнь).
        return PushOutcome{409, json{{"error", "counterparty_in_use"}, {"table", "counterparty"}, {"uuid", e.uuid}}
                                    .dump()};
    } catch (const InvalidRow& e) {
        // Необязательная колонка не того типа (TableSpec::optional_columns) —
        // тот же 400 invalid_row, что у json::exception ниже, батч откачен.
        return PushOutcome{400, json{{"error", "invalid_row"}, {"detail", e.detail}}.dump()};
    } catch (const db::QueryError& e) {
        // Транзакция уже откачена (см. db::Database::Transaction — ROLLBACK
        // в деструкторе, если не дошли до commit()).
        for (const auto& unique : kUniqueNames) {
            if (e.sqlstate != "23505" || e.constraint_name != unique.index) continue;
            auto conflicts = diagnose_name_conflicts(db, ledger_id, changes, unique);
            json arr = json::array();
            for (const auto& c : conflicts) {
                arr.push_back({{"table", c.table}, {"reason", c.reason}, {"uuid", c.uuid},
                                {"existing_uuid", c.existing_uuid}});
            }
            json body = {{"conflicts", arr}};
            // Контрагент (change debts, решение 2026-11-12): тот же conflicts[],
            // что у счёта (клиент переклеивает строку на existing_uuid), плюс
            // error — как требует спека debts. Ответ для счёта не меняется:
            // старые клиенты его уже разбирают.
            if (std::string(unique.table) == "counterparty") body["error"] = "duplicate_name";
            return PushOutcome{409, body.dump()};
        }
        if (e.sqlstate == "23505") {
            // Другой уникальный индекс, чем uq_account_name — например,
            // icon.name (uq_icon_name_reference/uq_icon_name_ledger, см.
            // wallet-api/schema/table/icon.sql) или currency.iso_code. Сервер не
            // диагностирует ЭТИ конфликты так же осмысленно (нет
            // существующего uuid, на который клиент мог бы переклеиться —
            // см. открытый вопрос в org/docs/TODO_mobile_sync.md), но 500 тут
            // хуже: клиент не отличил бы ожидаемый дубль от настоящего бага.
            // Осмысленный 409 без автоматического разрешения.
            return PushOutcome{409, json{{"error", "duplicate_key"},
                                          {"constraint", e.constraint_name}}
                                          .dump()};
        }
        if (e.sqlstate == "23503") {
            // Внешний ключ — например, счёт ссылается на icon_uuid, которого
            // сервер ещё не знает (порядок применения — сначала /sync/blobs,
            // потом строка icon, см. sync_repo.hpp) либо на acc_fr_uuid/
            // acc_to_uuid, ещё не отправленный в этом или прошлых батчах.
            //
            // table/uuid (см. parse_missing_reference выше) — НЕ всегда
            // присутствуют (составной FK, например acc_fr_uuid, не
            // разбирается) — тогда клиент получает только detail, как раньше,
            // и это по-прежнему фатально (см. Android SyncEngine.pushDirty,
            // parseMissingReference: null без обоих полей — не пробует
            // самовосстановиться). Когда они есть — клиент помечает
            // соответствующую локальную строку dirty=1 заново и повторяет
            // попытку следующим циклом (та же СХЕМА самовосстановления, что
            // уже была у конфликта имени счёта, см. "conflicts" выше) — сама
            // строка на сервере никак не создаётся ЗДЕСЬ, это только подсказка,
            // что переслать.
            json body = {{"error", "missing_reference"}, {"detail", std::string(e.what())}};
            if (auto ref = parse_missing_reference(e.message_detail)) {
                body["table"] = ref->table;
                body["uuid"] = ref->uuid;
            }
            return PushOutcome{409, body.dump()};
        }
        if (e.sqlstate == "23514") {
            // Нарушение CHECK — значение вне закрытого набора (например,
            // account.system_kind = 9 или account_asset.asset_type = 4). Это
            // ошибка протокола клиента, как и отсутствующее поле ниже, а не
            // внутренняя поломка: тот же 400 invalid_row, detail называет
            // ограничение.
            return PushOutcome{400, json{{"error", "invalid_row"},
                                          {"detail", "check_violation: " + e.constraint_name}}
                                          .dump()};
        }
        throw;
    } catch (const json::exception& e) {
        // Строка батча не несёт обязательного поля (row.at(col) в upsert_row
        // выше — например, старая версия клиента ещё не отправляет колонку,
        // добавленную в TableSpec::columns позже, см. account.system_kind/
        // kind — реальный случай 2026-09-09) либо несёт значение
        // неожиданного типа. Транзакция уже откачена (RAII-деструктор
        // db::Database::Transaction, тот же путь, что и у db::QueryError
        // выше). 400, а не необработанное исключение до
        // svr.set_exception_handler (main.cpp) — это ошибка ПРОТОКОЛА
        // конкретного батча (клиент прислал не то, что обещал), не
        // внутренняя поломка сервера; e.what() у nlohmann уже называет
        // отсутствующий ключ/тип, этого достаточно для диагностики без
        // утечки деталей SQL.
        return PushOutcome{400, json{{"error", "invalid_row"}, {"detail", std::string(e.what())}}
                                     .dump()};
    }
}

namespace {

// Общий каркас запроса на один поток изменений — см. sync_repo.hpp,
// "Курсор и страницы": WITH candidates — все строки новее курсора по всем
// таблицам потока; cutoff — seq строки на границе limit; внешний SELECT
// добирает ВСЕ строки с seq <= cutoff, а не только первые limit — так группа
// с одинаковым seq (один push-батч) никогда не разрезается между двумя
// страницами. COALESCE(MAX(seq), $cursor) — если кандидатов нет вообще,
// курсор остаётся тем же, а не съезжает на NULL.
struct CandidateQuery {
    std::string sql;
    std::vector<std::string> params;
};

CandidateQuery build_candidates(const std::vector<TableSpec>& tables, bool ledger_scoped) {
    std::string sql = "WITH candidates AS (";
    bool first = true;
    for (const auto& t : tables) {
        if (ledger_scoped) {
            // Обе области видимости участвуют в потоке леджера — "свои"
            // копии reference-таблиц (заполненный ledger_id) едут вместе с
            // остальными его данными, см. README wallet-api/schema, "Потоков два".
        } else if (t.scope != Scope::ReferenceOrLedger) {
            continue; // в потоке справочников только то, что бывает общим
        }
        if (!first) sql += " UNION ALL ";
        first = false;

        // to_jsonb(t.*) сериализует numeric как голое JSON-число — для
        // amount/rate это в точности та потеря точности, ради которой
        // сервер вообще завёл numeric (см. TableSpec::numeric_columns); а
        // bytea (TableSpec::hex_columns, например icon.content_sha256) —
        // как "\x..." текст, неудобный клиенту без собственного парсинга.
        // jsonb-конкатенация (||) переопределяет только эти ключи, остальные
        // колонки остаются как есть.
        std::string data_expr = "to_jsonb(" + t.name + ".*)";
        if (!t.numeric_columns.empty() || !t.hex_columns.empty()) {
            std::string patch = "jsonb_build_object(";
            bool first_field = true;
            for (const auto& col : t.numeric_columns) {
                if (!first_field) patch += ", ";
                first_field = false;
                patch += "'" + col + "', " + col + "::text";
            }
            for (const auto& col : t.hex_columns) {
                if (!first_field) patch += ", ";
                first_field = false;
                patch += "'" + col + "', encode(" + col + ",'hex')";
            }
            patch += ")";
            data_expr = "(" + data_expr + " || " + patch + ")";
        }

        sql += "SELECT '" + t.name + "' AS tbl, seq, " + data_expr + " AS data FROM " + t.name +
               " WHERE ";
        sql += ledger_scoped ? "ledger_id = $1 AND seq > $2" : "ledger_id IS NULL AND seq > $1";
    }
    sql += ")";
    return {sql, {}};
}

PullResult run_pull(db::Database& db, const std::string& sql, std::vector<std::string> params,
                     int64_t cursor) {
    auto res = db.exec(sql, params);

    PullResult result;
    result.next_seq = cursor;
    result.changes = json::object();
    for (const auto& row : res.rows) {
        const std::string& tbl = row.fields.at(0);
        int64_t seq = std::stoll(row.fields.at(1));
        json data = json::parse(row.fields.at(2));
        if (!result.changes.contains(tbl)) result.changes[tbl] = json::array();
        result.changes[tbl].push_back(std::move(data));
        if (seq > result.next_seq) result.next_seq = seq;
    }
    return result;
}

struct StreamState {
    int64_t head = 0;
    int64_t purged_seq = 0;
};

// Голова потока и до какого seq он вычищен; нет строки (леджер удалён) — 0/0.
StreamState stream_state(db::Database& db, const std::string& stream_id) {
    auto res = db.exec("SELECT seq, purged_seq FROM change_stream WHERE id = $1", {stream_id});
    if (res.rows.empty()) return {};
    return {std::stoll(res.rows.at(0).fields.at(0)), std::stoll(res.rows.at(0).fields.at(1))};
}

// Курсор дальше головы или отстал от чистки — см. PullResult::reset. Голова
// и purged_seq только растут, так что гонка с параллельным push/чисткой
// ложного "ahead" не даст, а "purged" по уже вычищенному — и есть верный
// ответ. Курсор переводится на 0, страница читается с начала.
// purged_seq потока возвращается через out-параметр — им sync.cpp отмечает
// начало загрузки с нуля (device.*_load_base_seq).
ResetReason rewind_if_needed(db::Database& db, const std::string& stream_id, int64_t& cursor,
                             std::optional<int64_t> load_base, int64_t& purged_seq) {
    auto state = stream_state(db, stream_id);
    purged_seq = state.purged_seq;
    if (cursor <= 0) return ResetReason::None;
    auto reason = reset_reason_for(cursor, state.head, state.purged_seq, load_base);
    if (reason == ResetReason::Ahead) {
        applog::warn("pull cursor ahead of stream head — rewinding to 0",
                     {{"event", "sync_pull_cursor_reset"}, {"stream_id", stream_id}, {"cursor", cursor}});
    } else if (reason == ResetReason::Purged) {
        applog::info("pull cursor behind purged tombstones — rewinding to 0",
                     {{"event", "sync_pull_cursor_purged"},
                      {"stream_id", stream_id},
                      {"cursor", cursor},
                      {"purged_seq", state.purged_seq}});
    }
    if (reason != ResetReason::None) cursor = 0;
    return reason;
}

void apply_reset(PullResult& result, ResetReason reason) {
    result.reset = reason != ResetReason::None;
    result.reset_reason = reset_reason_name(reason);
}

std::string join_and(const std::vector<std::string>& parts) {
    std::string out;
    for (const auto& p : parts) {
        if (!out.empty()) out += " AND ";
        out += p;
    }
    return out;
}

} // namespace

const char* const kReferenceStreamId = "00000000-0000-0000-0000-000000000001";

ResetReason reset_reason_for(int64_t cursor, int64_t head, int64_t purged_seq, std::optional<int64_t> load_base) {
    if (cursor <= 0) return ResetReason::None;
    if (cursor > head) return ResetReason::Ahead;
    if (cursor < purged_seq && !(load_base && purged_seq <= *load_base)) return ResetReason::Purged;
    return ResetReason::None;
}

const char* reset_reason_name(ResetReason reason) {
    switch (reason) {
    case ResetReason::Ahead: return "ahead";
    case ResetReason::Purged: return "purged";
    case ResetReason::None: break;
    }
    return "";
}

PullResult pull_ledger_stream(db::Database& db, const std::string& ledger_id, int64_t cursor,
                               int limit, std::optional<int64_t> load_base) {
    int64_t purged = 0;
    auto reason = rewind_if_needed(db, ledger_id, cursor, load_base, purged);
    auto candidates = build_candidates(pull_tables(), /*ledger_scoped=*/true);
    std::string sql = candidates.sql +
                       ", cutoff AS (SELECT COALESCE(MAX(seq), $2) AS max_seq FROM "
                       "(SELECT seq FROM candidates ORDER BY seq LIMIT $3) top_n) "
                       "SELECT tbl, seq, data FROM candidates, cutoff "
                       "WHERE candidates.seq <= cutoff.max_seq ORDER BY seq";
    auto result = run_pull(db, sql, {ledger_id, std::to_string(cursor), std::to_string(limit)}, cursor);
    apply_reset(result, reason);
    result.purged_seq = purged;
    return result;
}

PullResult pull_reference_stream(db::Database& db, int64_t cursor, int limit, std::optional<int64_t> load_base) {
    int64_t purged = 0;
    auto reason = rewind_if_needed(db, kReferenceStreamId, cursor, load_base, purged);
    auto candidates = build_candidates(pull_tables(), /*ledger_scoped=*/false);
    std::string sql = candidates.sql +
                       ", cutoff AS (SELECT COALESCE(MAX(seq), $1) AS max_seq FROM "
                       "(SELECT seq FROM candidates ORDER BY seq LIMIT $2) top_n) "
                       "SELECT tbl, seq, data FROM candidates, cutoff "
                       "WHERE candidates.seq <= cutoff.max_seq ORDER BY seq";
    auto result = run_pull(db, sql, {std::to_string(cursor), std::to_string(limit)}, cursor);
    apply_reset(result, reason);
    result.purged_seq = purged;
    return result;
}

// --- Срок хранения tombstone ----------------------------------------------

void record_ack(db::Database& db, const std::string& device_id, std::optional<int64_t> ledger_cursor,
                int64_t reference_cursor, std::optional<int64_t> ledger_load_base,
                std::optional<int64_t> reference_load_base) {
    // '' -> NULL -> COALESCE оставляет прежнее значение: курсор от чужого
    // леджера подтверждением не считается (см. sync.cpp), отметка начала
    // загрузки пишется только при старте с нуля.
    auto opt = [](std::optional<int64_t> v) { return v ? std::to_string(*v) : std::string{}; };
    db.exec("UPDATE device SET "
            "  last_ack_seq = COALESCE(NULLIF($2, '')::bigint, last_ack_seq), "
            "  last_ack_reference_seq = $3::bigint, "
            "  ledger_load_base_seq = COALESCE(NULLIF($4, '')::bigint, ledger_load_base_seq), "
            "  reference_load_base_seq = COALESCE(NULLIF($5, '')::bigint, reference_load_base_seq) "
            "WHERE id = $1",
            {device_id, opt(ledger_cursor), std::to_string(reference_cursor), opt(ledger_load_base),
             opt(reference_load_base)});
}

LoadBases device_load_bases(db::Database& db, const std::string& device_id) {
    auto res = db.exec("SELECT COALESCE(ledger_load_base_seq::text, ''), COALESCE(reference_load_base_seq::text, '') "
                       "FROM device WHERE id = $1",
                       {device_id});
    LoadBases out;
    if (res.rows.empty()) return out;
    const auto& f = res.rows.at(0).fields;
    if (!f.at(0).empty()) out.ledger = std::stoll(f.at(0));
    if (!f.at(1).empty()) out.reference = std::stoll(f.at(1));
    return out;
}

int64_t stream_horizon(db::Database& db, const std::string& stream_id, int device_ttl_days) {
    bool reference = stream_id == kReferenceStreamId;
    // last_seen_at IS NULL не проходит сравнение — такое устройство и так
    // ни разу не обращалось к /sync/*. LEAST с головой: подтверждение от
    // старого клиента без ledger_id теоретически может обогнать голову
    // нового леджера, чистить дальше головы нечего.
    std::string sql =
        "SELECT LEAST(cs.seq, COALESCE(("
        "  SELECT MIN(" + std::string(reference ? "d.last_ack_reference_seq" : "d.last_ack_seq") + ")"
        "  FROM device d WHERE " +
        (reference ? std::string("d.last_ack_reference_seq IS NOT NULL")
                   : std::string("d.ledger_id = cs.id AND d.last_ack_seq IS NOT NULL")) +
        "  AND d.last_seen_at >= now() - make_interval(days => $2::int)"
        "), cs.seq)) FROM change_stream cs WHERE cs.id = $1";
    auto res = db.exec(sql, {stream_id, std::to_string(device_ttl_days)});
    if (res.rows.empty()) return 0;
    return std::stoll(res.rows.at(0).fields.at(0));
}

const std::vector<TableRef>& sync_table_refs() {
    // Сверено с schema/table/*.sql (REFERENCES/FOREIGN KEY между таблицами
    // синка). Новая ссылка между таблицами синка — сюда, иначе DELETE чистки
    // упадёт на FK (NO ACTION) или молча утащит каскадом живые строки
    // (CASCADE).
    static const std::vector<TableRef> refs = {
        {"account", {"icon_uuid"}, "icon", {"uuid"}},
        {"account_operating", {"ledger_id", "uuid"}, "account", {"ledger_id", "uuid"}},
        {"account_operating", {"currency_uuid"}, "currency", {"uuid"}},
        {"account_asset", {"ledger_id", "uuid"}, "account_operating", {"ledger_id", "uuid"}},
        {"counterparty", {"icon_uuid"}, "icon", {"uuid"}},
        {"account_debt", {"ledger_id", "uuid"}, "account_operating", {"ledger_id", "uuid"}},
        {"account_debt", {"ledger_id", "counterparty_uuid"}, "counterparty", {"ledger_id", "uuid"}},
        {"operation", {"ledger_id", "acc_fr_uuid"}, "account", {"ledger_id", "uuid"}},
        {"operation", {"ledger_id", "acc_to_uuid"}, "account", {"ledger_id", "uuid"}},
        {"operation_link", {"ledger_id", "main_uuid"}, "operation", {"ledger_id", "uuid"}},
        {"operation_link", {"ledger_id", "link_uuid"}, "operation", {"ledger_id", "uuid"}},
        {"operation_template_step", {"ledger_id", "template_uuid"}, "operation_template", {"ledger_id", "uuid"}},
        {"operation_template_step", {"ledger_id", "acc_fr_uuid"}, "account", {"ledger_id", "uuid"}},
        {"operation_template_step", {"ledger_id", "acc_to_uuid"}, "account", {"ledger_id", "uuid"}},
        {"currency", {"icon_uuid"}, "icon", {"uuid"}},
        {"currency_pair", {"base_currency_uuid"}, "currency", {"uuid"}},
        {"currency_pair", {"quote_currency_uuid"}, "currency", {"uuid"}},
        {"currency_pair_rate", {"currency_pair_uuid"}, "currency_pair", {"uuid"}},
        {"currency_conversion", {"from_currency_uuid"}, "currency", {"uuid"}},
        {"currency_conversion", {"to_currency_uuid"}, "currency", {"uuid"}},
        {"currency_conversion", {"currency_pair_uuid"}, "currency_pair", {"uuid"}},
    };
    return refs;
}

const std::vector<std::string>& purge_order() {
    static const std::vector<std::string> order = {
        "operation_template_step", "operation_template",
        "operation_link",      "operation",          "account_asset", "account_debt", "counterparty",
        "account_operating",   "account",            "currency_conversion",
        "currency_pair_rate",  "currency_pair",      "currency",      "icon",
    };
    return order;
}

std::vector<PurgeStatement> build_purge_statements(bool ledger_stream) {
    std::vector<PurgeStatement> out;
    for (const auto& table : purge_order()) {
        const TableSpec* spec = find_spec(pull_tables(), table);
        if (spec == nullptr) continue; // юнит-тест не даёт этому случиться
        if (!ledger_stream && spec->scope != Scope::ReferenceOrLedger) continue;

        std::vector<std::string> where = {
            ledger_stream ? "p.ledger_id = $1" : "p.ledger_id IS NULL",
            "p.deleted_at IS NOT NULL",
            ledger_stream ? "p.seq <= $2" : "p.seq <= $1",
        };
        // Ссылки ищутся без фильтра по леджеру и по deleted_at: строка
        // любого леджера (свой счёт на общую иконку) и любой tombstone тоже
        // держат родителя — иначе DELETE упал бы на FK или унёс бы их
        // каскадом.
        for (const auto& ref : sync_table_refs()) {
            if (ref.parent != table) continue;
            std::vector<std::string> match;
            for (std::size_t i = 0; i < ref.child_columns.size(); ++i) {
                match.push_back("c." + ref.child_columns[i] + " = p." + ref.parent_columns[i]);
            }
            where.push_back("NOT EXISTS (SELECT 1 FROM " + ref.child + " c WHERE " + join_and(match) + ")");
        }
        out.push_back({table, "DELETE FROM " + table + " p WHERE " + join_and(where)});
    }
    return out;
}

PurgeStats purge_stream(db::Database& db, const std::string& stream_id, int64_t horizon) {
    bool ledger_stream = stream_id != kReferenceStreamId;
    PurgeStats stats;
    stats.horizon = horizon;

    auto tx = db.begin_transaction();
    for (const auto& st : build_purge_statements(ledger_stream)) {
        // RETURNING 1 — у Result нет счётчика затронутых строк, а число
        // удалённых нужно для лога.
        auto res = ledger_stream ? tx.exec(st.sql + " RETURNING 1", {stream_id, std::to_string(horizon)})
                                 : tx.exec(st.sql + " RETURNING 1", {std::to_string(horizon)});
        stats.deleted_rows += static_cast<int64_t>(res.rows.size());
    }
    auto res = tx.exec("UPDATE change_stream SET purged_seq = GREATEST(purged_seq, $2::bigint) "
                       "WHERE id = $1 RETURNING purged_seq",
                       {stream_id, std::to_string(horizon)});
    if (!res.rows.empty()) stats.purged_seq = std::stoll(res.rows.at(0).fields.at(0));
    tx.commit();
    return stats;
}

std::optional<PurgeStats> maybe_purge_stream(db::Database& db, const std::string& stream_id,
                                             int device_ttl_days) {
    // Атомарный слот: из двух параллельных pull слот получит один, второй
    // увидит свежий purged_at. Слот занимается ДО чистки и отдельно от неё —
    // упавшая чистка повторится через час, а не на каждом pull.
    auto slot = db.exec("UPDATE change_stream SET purged_at = now() "
                        "WHERE id = $1 AND (purged_at IS NULL OR purged_at < now() - interval '1 hour') "
                        "RETURNING id",
                        {stream_id});
    if (slot.rows.empty()) return std::nullopt;

    int64_t horizon = stream_horizon(db, stream_id, device_ttl_days);
    auto stats = purge_stream(db, stream_id, horizon);
    applog::info("sync tombstones purged",
                 {{"event", "sync_tombstone_purge"},
                  {"stream_id", stream_id},
                  {"horizon", stats.horizon},
                  {"purged_seq", stats.purged_seq},
                  {"deleted_rows", stats.deleted_rows}});
    return stats;
}

} // namespace sync_repo
