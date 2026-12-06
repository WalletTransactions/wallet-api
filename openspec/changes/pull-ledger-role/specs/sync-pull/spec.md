## ADDED Requirements

### Requirement: Роль вызывающего в ответе
Блок `ledger` ответа `GET /sync/pull` SHALL содержать поле `role` — роль вызывающего в этом леджере (`ledger_member.role`: `owner`, `member` или `reader`). Поле SHALL присутствовать в каждом ответе, в том числе со сбросом курсора и без изменений. Остальные поля ответа не меняются.

#### Scenario: Читатель
- **WHEN** участник с ролью `reader` делает pull
- **THEN** в ответе `ledger.role` равно `reader`

#### Scenario: Владелец
- **WHEN** владелец леджера делает pull с курсором, равным голове
- **THEN** `changes` пуст, `ledger.role` равно `owner`

#### Scenario: Роль изменилась
- **WHEN** владелец сменил участнику роль с `member` на `reader`, и тот делает следующий pull
- **THEN** в ответе `ledger.role` равно `reader`
