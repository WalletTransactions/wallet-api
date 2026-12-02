# Spec Delta

## ADDED Requirements

### Requirement: Шаблоны операций в потоке леджера
Поток `ledger` SHALL отдавать строки `operation_template` и
`operation_template_step` наравне с остальными таблицами: полным набором
колонок, с `seq` больше курсора, в группе своего `seq`, с tombstone у
удалённых. `operation_template.total_amount` и `operation_template_step.amount_value`
SHALL отдаваться JSON-строками с десятичной записью, `start_date` — локальным
временем без часового пояса. Колонок `is_active` и `last_date` в строке нет.
Поток `reference` шаблонов не содержит.

#### Scenario: Шаблон с шагами
- **WHEN** устройство делает pull с курсором 0, а в леджере есть шаблон с двумя шагами
- **THEN** `ledger.changes.operation_template` содержит шаблон, `ledger.changes.operation_template_step` — оба шага

#### Scenario: Сумма шага
- **WHEN** push записал `amount_value` = `"50.00"`
- **THEN** pull отдаёт `amount_value` строкой `"50.00"`, а не числом

#### Scenario: Удалённый шаблон
- **WHEN** шаблон мягко удалён после курсора клиента
- **THEN** шаблон и его шаги приходят в `ledger.changes` с непустым `deleted_at` в одной странице

#### Scenario: Справочники
- **WHEN** устройство читает поток `reference`
- **THEN** в `reference.changes` нет ни `operation_template`, ни `operation_template_step`
