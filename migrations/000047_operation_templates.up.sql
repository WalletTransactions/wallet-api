-- sync-operation-templates (wallet-api/openspec/changes/sync-operation-templates):
-- шаблоны операций леджера и их шаги — две синхронизируемые таблицы потока
-- ledger по образцу counterparty/account_debt (000036).
--
-- 1. operation_template — заголовок шаблона и параметры расписания повторов.
--    is_active и last_date НЕ хранятся (design D2): включённость расписания и
--    дата последнего созданного повтора — состояние конкретного устройства.
-- 2. operation_template_step — шаг «откуда → куда» со своим режимом суммы.
--    Уникальности (шаблон, num) нет намеренно (design D7): два устройства могут
--    независимо добавить шаг с одним номером, номера выравнивает клиент.
--
-- Ссылки шага на счета — NO ACTION DEFERRABLE INITIALLY IMMEDIATE (как
-- account_debt → counterparty): push проверяется сразу (409 missing_reference),
-- удаление леджера откладывает проверку до COMMIT (account_deletion_repo).
-- Ссылка шага на шаблон — ON DELETE CASCADE. Мягкое удаление счёта шаг не
-- трогает (design D5), мягкое удаление шаблона гасит шаги — в push_batch
-- (src/sync_repo.cpp, cascade_rules()), как у operation_link.
-- wallet_reader читает новые таблицы по ALTER DEFAULT PRIVILEGES из 000002, как и
-- все остальные; явный GRANT не нужен — отчёты шаблоны не используют.
-- Читаемые зеркала — schema/table/operation_template.sql и
-- operation_template_step.sql.

CREATE TABLE operation_template (
    uuid          uuid          NOT NULL,
    ledger_id     uuid          NOT NULL REFERENCES ledger (id) ON DELETE CASCADE,
    seq           bigint        NOT NULL,
    deleted_at    timestamptz,
    updated_at    timestamptz   NOT NULL DEFAULT now(),
    updated_by    uuid REFERENCES device (id) ON DELETE SET NULL,

    name          text          NOT NULL,
    comment       text          NOT NULL DEFAULT '',
    total_amount  numeric(20,8) CHECK (total_amount IS NULL OR total_amount >= 0),
    frequency     smallint      CHECK (frequency IS NULL OR frequency BETWEEN 0 AND 3),
    interval      integer       NOT NULL DEFAULT 1 CHECK (interval >= 1),
    week_days     smallint      NOT NULL DEFAULT 0 CHECK (week_days BETWEEN 0 AND 127),
    start_date    timestamp,
    end_date      date,

    CONSTRAINT pk_operation_template PRIMARY KEY (ledger_id, uuid)
);

CREATE INDEX ix_operation_template_sync ON operation_template (ledger_id, seq);

CREATE TRIGGER trg_operation_template_updated_at BEFORE UPDATE ON operation_template
    FOR EACH ROW EXECUTE FUNCTION set_updated_at();

COMMENT ON TABLE operation_template IS
    'Шаблон операций леджера (одна или несколько проводок, запускаются вручную или по расписанию повторов). Общий для всех устройств и участников леджера. Включённость расписания и дата последнего повтора на сервере не хранятся — это состояние устройства.';
COMMENT ON COLUMN operation_template.uuid IS 'Идентификатор шаблона, выдаёт клиент; постоянный при правках.';
COMMENT ON COLUMN operation_template.ledger_id IS 'Леджер-владелец.';
COMMENT ON COLUMN operation_template.seq IS 'Версия строки в потоке изменений леджера.';
COMMENT ON COLUMN operation_template.deleted_at IS 'Момент мягкого удаления; NULL — шаблон жив. Удаление гасит шаги шаблона.';
COMMENT ON COLUMN operation_template.updated_at IS 'Момент последнего изменения строки — только диагностика.';
COMMENT ON COLUMN operation_template.updated_by IS 'Устройство, применившее последнее изменение этой строки.';
COMMENT ON COLUMN operation_template.name IS 'Название шаблона. Уникальности нет: одноимённые шаблоны с разных устройств не сливаются.';
COMMENT ON COLUMN operation_template.comment IS 'Комментарий шаблона; пустая строка — без комментария.';
COMMENT ON COLUMN operation_template.total_amount IS 'Общая сумма по умолчанию; NULL — вводится при запуске.';
COMMENT ON COLUMN operation_template.frequency IS 'Частота повтора: 0 — ежедневно, 1 — еженедельно, 2 — ежемесячно, 3 — ежегодно; NULL — шаблон без расписания.';
COMMENT ON COLUMN operation_template.interval IS 'Шаг повтора («каждые N недель»), не меньше 1; у остальных частот 1.';
COMMENT ON COLUMN operation_template.week_days IS 'Дни недели еженедельного повтора, битовая маска: пн = 1, вт = 2, … вс = 64; 0 — день недели даты начала.';
COMMENT ON COLUMN operation_template.start_date IS 'С какой даты и времени повторять (локальное время без часового пояса, как operation.date); время берут созданные операции. NULL — расписания нет.';
COMMENT ON COLUMN operation_template.end_date IS 'До какой даты включительно; NULL — без окончания.';

CREATE TABLE operation_template_step (
    uuid              uuid          NOT NULL,
    ledger_id         uuid          NOT NULL REFERENCES ledger (id) ON DELETE CASCADE,
    seq               bigint        NOT NULL,
    deleted_at        timestamptz,
    updated_at        timestamptz   NOT NULL DEFAULT now(),
    updated_by        uuid REFERENCES device (id) ON DELETE SET NULL,

    template_uuid     uuid          NOT NULL,
    num               integer       NOT NULL CHECK (num >= 1),
    acc_fr_uuid       uuid          NOT NULL,
    acc_to_uuid       uuid          NOT NULL,
    amount_mode       smallint      NOT NULL CHECK (amount_mode BETWEEN 0 AND 2),
    amount_value      numeric(20,8) CHECK (amount_value IS NULL OR amount_value >= 0),
    comment           text          NOT NULL DEFAULT '',
    commission_of_num integer       CHECK (commission_of_num IS NULL OR (commission_of_num >= 1 AND commission_of_num <> num)),

    CONSTRAINT pk_operation_template_step PRIMARY KEY (ledger_id, uuid),
    CONSTRAINT fk_op_tpl_step_template
        FOREIGN KEY (ledger_id, template_uuid) REFERENCES operation_template (ledger_id, uuid)
        ON DELETE CASCADE,
    CONSTRAINT fk_op_tpl_step_acc_fr
        FOREIGN KEY (ledger_id, acc_fr_uuid) REFERENCES account (ledger_id, uuid)
        ON DELETE NO ACTION DEFERRABLE INITIALLY IMMEDIATE,
    CONSTRAINT fk_op_tpl_step_acc_to
        FOREIGN KEY (ledger_id, acc_to_uuid) REFERENCES account (ledger_id, uuid)
        ON DELETE NO ACTION DEFERRABLE INITIALLY IMMEDIATE
);

CREATE INDEX ix_operation_template_step_sync ON operation_template_step (ledger_id, seq);
CREATE INDEX ix_operation_template_step_template ON operation_template_step (ledger_id, template_uuid);
CREATE INDEX ix_operation_template_step_acc_fr ON operation_template_step (ledger_id, acc_fr_uuid);
CREATE INDEX ix_operation_template_step_acc_to ON operation_template_step (ledger_id, acc_to_uuid);

CREATE TRIGGER trg_operation_template_step_updated_at BEFORE UPDATE ON operation_template_step
    FOR EACH ROW EXECUTE FUNCTION set_updated_at();

COMMENT ON TABLE operation_template_step IS
    'Шаг шаблона операций: одна проводка «откуда → куда» со своим режимом суммы. Уникальности номера среди шагов шаблона нет — номера выравнивает клиент после слияния правок с разных устройств.';
COMMENT ON COLUMN operation_template_step.uuid IS 'Идентификатор шага, выдаёт клиент; постоянный при правках шаблона.';
COMMENT ON COLUMN operation_template_step.ledger_id IS 'Леджер-владелец.';
COMMENT ON COLUMN operation_template_step.seq IS 'Версия строки в потоке изменений леджера — своя, отдельная от operation_template.seq.';
COMMENT ON COLUMN operation_template_step.deleted_at IS 'Момент мягкого удаления; NULL — шаг жив. Шаги удалённого шаблона гасятся вместе с ним.';
COMMENT ON COLUMN operation_template_step.updated_at IS 'Момент последнего изменения строки — только диагностика.';
COMMENT ON COLUMN operation_template_step.updated_by IS 'Устройство, применившее последнее изменение этой строки.';
COMMENT ON COLUMN operation_template_step.template_uuid IS 'Шаблон, которому принадлежит шаг.';
COMMENT ON COLUMN operation_template_step.num IS 'Порядок шага в шаблоне, с 1.';
COMMENT ON COLUMN operation_template_step.acc_fr_uuid IS 'Счёт «откуда» (кошелёк или статья). Мягкое удаление счёта шаг не удаляет.';
COMMENT ON COLUMN operation_template_step.acc_to_uuid IS 'Счёт «куда» (кошелёк или статья). Мягкое удаление счёта шаг не удаляет.';
COMMENT ON COLUMN operation_template_step.amount_mode IS 'Режим суммы: 0 — фикс, 1 — процент от общей суммы, 2 — остаток.';
COMMENT ON COLUMN operation_template_step.amount_value IS 'Число для режимов «фикс» и «процент»; у «остатка» NULL.';
COMMENT ON COLUMN operation_template_step.comment IS 'Комментарий шага; пустая строка — берётся комментарий шаблона.';
COMMENT ON COLUMN operation_template_step.commission_of_num IS 'Номер основного шага, если этот шаг — комиссия к нему; NULL — не комиссия.';
