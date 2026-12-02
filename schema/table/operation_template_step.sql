-- Шаг шаблона операций (change sync-operation-templates, миграция 000047):
-- одна проводка «откуда → куда» со своим режимом суммы. Уникальности номера
-- среди шагов шаблона нет намеренно: два устройства могут независимо добавить
-- шаг с одним номером, номера выравнивает клиент. Мягкое удаление шаблона гасит
-- шаги в push_batch (cascade_rules()); мягкое удаление счёта шаг не трогает.
-- wallet_reader читает таблицу по умолчанию схемы (ALTER DEFAULT PRIVILEGES).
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
