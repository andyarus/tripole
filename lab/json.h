#pragma once
#include "api.h"
#include <QJsonArray>
#include <QJsonDocument>

namespace lab {
namespace json_detail {

inline int fieldCount(const QJsonValue& value)
{
    int count = 0;
    if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (!it.key().isValidUtf16()) throw Error{400, "Неверное имя поля JSON"};
            count += 1 + fieldCount(it.value());
        }
    } else if (value.isArray()) {
        const auto items = value.toArray();
        for (const auto item : items) count += fieldCount(item);
    } else if (value.isString() && !value.toString().isValidUtf16()) {
        throw Error{400, "Неверный символ Юникода"};
    }
    return count;
}

} // namespace json_detail

// Shared by the HTTP envelope and the JSON archive inside an import. Qt
// accepts unknown escapes and retains only the last value of each key.
// Count separators outside string literals before Qt merges duplicate keys.
inline QJsonObject strictObject(const QByteArray& bytes)
{
    if (!bytes.isValidUtf8()) throw Error{400, "Ожидается UTF-8"};
    int fields = 0;
    int depth = 0;
    bool quoted = false;
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const char c = bytes.at(i);
        if (quoted && c == '\\') {
            if (++i == bytes.size() || !QByteArrayView("\"\\/bfnrtu").contains(bytes.at(i)))
                throw Error{400, "Неверное экранирование в JSON"};
        } else if (c == '"') {
            quoted = !quoted;
        } else if (quoted) {
            if (static_cast<unsigned char>(c) < 32)
                throw Error{400, "Управляющий символ внутри строки JSON"};
        } else if (c == '{' || c == '[') {
            if (++depth > 8) throw Error{400, "Чрезмерная вложенность JSON"};
        } else if (c == '}' || c == ']') {
            if (--depth < 0) throw Error{400, "Неверная структура JSON"};
        } else if (c == ':') {
            ++fields;
        } else if (c == '-' || c == '+' || c == '.' ||
                   ((c == 'e' || c == 'E') && i && bytes.at(i - 1) >= '0' && bytes.at(i - 1) <= '9')) {
            // Inbound ids, thresholds and archival timings are unsigned integers.
            throw Error{400, "Нужно целое число без знака и показателя степени"};
        }
    }
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) throw Error{400, "Требуется объект JSON"};
    if (fields != json_detail::fieldCount(doc.object()))
        throw Error{400, "Повторяющиеся поля JSON"};
    return doc.object();
}
} // namespace lab
