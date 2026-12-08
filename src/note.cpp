#include "note.h"

QString Note::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled") : trimmed;
}

QJsonObject Note::toJson() const
{
    return {
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("body"), body},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
    };
}

Note Note::fromJson(const QJsonObject &json)
{
    Note note;
    note.id = json.value(QStringLiteral("id")).toString();
    note.title = json.value(QStringLiteral("title")).toString();
    note.body = json.value(QStringLiteral("body")).toString();
    note.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
    note.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(), Qt::ISODateWithMs);
    return note;
}