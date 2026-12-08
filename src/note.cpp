#include "note.h"

#include <QJsonArray>

QString Note::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled") : trimmed;
}

QJsonObject Note::toJson() const
{
    QJsonObject object {
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("body"), body},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
    };

    QJsonArray files;
    for (const QString &path : documents) {
        files.append(path);
    }
    object.insert(QStringLiteral("documents"), files);

    QJsonArray anchorArray;
    for (const Anchor &anchor : anchors) {
        anchorArray.append(anchor.toJson());
    }
    object.insert(QStringLiteral("anchors"), anchorArray);
    return object;
}

Note Note::fromJson(const QJsonObject &json)
{
    Note note;
    note.id = json.value(QStringLiteral("id")).toString();
    note.title = json.value(QStringLiteral("title")).toString();
    note.body = json.value(QStringLiteral("body")).toString();
    note.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
    note.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(), Qt::ISODateWithMs);

    const QJsonArray files = json.value(QStringLiteral("documents")).toArray();
    for (const QJsonValue &value : files) {
        const QString path = value.toString();
        if (!path.isEmpty()) {
            note.documents.append(path);
        }
    }

    const QJsonArray anchorArray = json.value(QStringLiteral("anchors")).toArray();
    for (const QJsonValue &value : anchorArray) {
        if (value.isObject()) {
            note.anchors.append(Anchor::fromJson(value.toObject()));
        }
    }
    return note;
}