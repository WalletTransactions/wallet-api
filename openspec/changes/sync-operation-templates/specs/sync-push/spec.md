# Spec Delta

## MODIFIED Requirements

### Requirement: Состав запроса
Тело push SHALL быть JSON-объектом с непустым `batch_id` и объектом
`changes` вида `{"<таблица>": [строки]}` (схема — `openapi.yaml`,
`syncPush`). Синхронизируемые таблицы: `icon`, `currency`, `currency_pair`,
`currency_pair_rate`, `currency_conversion`, `account`, `account_operating`,
`account_asset`, `counterparty`, `account_debt`, `operation`,
`operation_link`, `operation_template`, `operation_template_step`.

#### Scenario: Нет batch_id
- **WHEN** тело push не содержит `batch_id`
- **THEN** ответ `400`, ничего не применено

#### Scenario: batch_id не uuid
- **WHEN** `batch_id` — не строка в формате uuid (например, `"b1"` или число)
- **THEN** ответ `400` с `error` = `invalid_batch_id`, ничего не применено

#### Scenario: Тело не JSON
- **WHEN** тело push не разбирается как JSON
- **THEN** ответ `400` с `error` = `invalid JSON body`

#### Scenario: Батч с признаком актива
- **WHEN** `changes` содержит массив `account_asset`
- **THEN** его строки применяются, а не пропускаются как неизвестная таблица

#### Scenario: Батч с контрагентами и долгами
- **WHEN** `changes` содержит массивы `counterparty` и `account_debt`
- **THEN** их строки применяются, а не пропускаются как неизвестные таблицы

#### Scenario: Батч с шаблонами
- **WHEN** `changes` содержит массивы `operation_template` и `operation_template_step`
- **THEN** их строки применяются, а не пропускаются как неизвестные таблицы

### Requirement: Порядок применения по зависимостям
Таблицы батча SHALL применяться в порядке `icon`, `currency`,
`currency_pair`, `currency_pair_rate`, `currency_conversion`, `account`,
`account_operating`, `account_asset`, `counterparty`, `account_debt`,
`operation`, `operation_link`, `operation_template`,
`operation_template_step`, независимо от порядка ключей в теле, чтобы
ссылки внутри одного батча разрешались.

#### Scenario: Новая валюта и кошелёк в ней одним батчем
- **WHEN** батч несёт новую `currency` и `account_operating`, ссылающуюся на неё
- **THEN** батч применяется без ошибки внешнего ключа

#### Scenario: Новый актив одним батчем
- **WHEN** батч несёт новые `account`, `account_operating` и `account_asset` одного кошелька
- **THEN** батч применяется без ошибки внешнего ключа

#### Scenario: Новый долг одним батчем
- **WHEN** батч несёт новые `counterparty`, `account`, `account_operating`, `account_debt` и `operation` на этот кошелёк
- **THEN** батч применяется без ошибки внешнего ключа

#### Scenario: Новый кошелёк и шаблон на него одним батчем
- **WHEN** батч несёт новые `account`, `account_operating`, `operation_template` и `operation_template_step` со ссылкой на этот кошелёк
- **THEN** батч применяется без ошибки внешнего ключа
