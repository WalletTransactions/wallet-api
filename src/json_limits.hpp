// Пределы на ФОРМУ тела запроса, проверяемые ДО разбора JSON. Отдельно от
// предела РАЗМЕРА тела (svr.set_payload_max_length в main.cpp): тело в десятки
// килобайт укладывается в 8 МБ, но всё равно роняет процесс, если оно глубоко
// вложено.
//
// nlohmann::json разбирает вход итеративно (сам parse не переполняется), но
// копирование значения, dump() и ДАЖЕ его деструктор рекурсивны — на глубоко
// вложенном JSON они переполняют стек (upstream nlohmann/json #5387, не закрыт
// в вендоренной 3.12.0). /sync/push копирует поддерево changes и разрушает
// тело; общий пролог /sync/pull тоже разбирает тело ради device_name. Поэтому
// слишком вложенное тело отвергается здесь, ДО json::parse — дерево такой
// глубины не строится вовсе, и ни копия, ни dump, ни деструктор его не увидят.
#pragma once

#include <cstddef>
#include <string>

namespace json_limits {

// Предельная вложенность {}/[] в теле запроса. Реальный батч синка — таблица →
// массив строк → объект строки → скаляр, то есть 3–4 уровня; 64 с огромным
// запасом покрывает любые будущие вложенные поля и при этом на порядки ниже
// порога, на котором рекурсия в nlohmann переполняет стек (десятки тысяч
// уровней).
constexpr int kMaxJsonDepth = 64;

// true, если максимальная вложенность {}/[] в text не превышает max_depth.
// Полного разбора JSON не требует — достаточно линейного прохода по тексту со
// слежением за строковым литералом (скобки внутри строки не считаются) и
// экранированием. Синтаксическую валидность не проверяет: невалидный JSON
// пройдёт этот фильтр и будет отвергнут самим json::parse — здесь важен только
// верхний предел глубины.
inline bool within_depth(const std::string& text, int max_depth = kMaxJsonDepth) {
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (char c : text) {
        if (in_string) {
            if (escaped) {
                escaped = false; // любой символ после '\' — литеральный
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        switch (c) {
        case '"':
            in_string = true;
            break;
        case '{':
        case '[':
            if (++depth > max_depth) return false;
            break;
        case '}':
        case ']':
            if (depth > 0) --depth;
            break;
        default:
            break;
        }
    }
    return true;
}

} // namespace json_limits
