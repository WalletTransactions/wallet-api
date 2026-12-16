## ADDED Requirements

### Requirement: Тождественный курс без вызова функций курса

`v_operation_eq` SHALL для строки, у которой валюта операции совпадает с валютой эквивалента, возвращать курс `1` и дату курса `2000-01-01` без вызова `rate_direct`, `rate_by_route`. Значения `max_date_rate`, `rate`, `amount_eq` MUST совпадать с теми, что давала прежняя реализация.

#### Scenario: операция в валюте эквивалента
- **WHEN** валюта операции равна валюте эквивалента
- **THEN** `rate = 1`, `max_date_rate = 2000-01-01`, `amount_eq = round(amount, precision)`
