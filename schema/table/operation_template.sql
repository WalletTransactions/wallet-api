-- Шаблон операций леджера (change sync-operation-templates, миграция 000047):
-- заголовок и параметры расписания повторов. Шаги — operation_template_step.
-- is_active и last_date здесь НЕТ намеренно: включённость расписания и дата
-- последнего повтора — состояние конкретного устройства, на сервер не уходят.
-- wallet_reader читает таблицу по умолчанию схемы (ALTER DEFAULT PRIVILEGES);
-- отчёты шаблоны не используют.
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
