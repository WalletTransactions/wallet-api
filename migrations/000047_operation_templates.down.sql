-- Откат 000047 sync-operation-templates: таблицы шаблонов уносятся без следа
-- (шаги раньше шаблонов). Операции, созданные по шаблонам, лежат в operation
-- и откатом не затрагиваются.
DROP TABLE operation_template_step;
DROP TABLE operation_template;
