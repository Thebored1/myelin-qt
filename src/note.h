#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>

struct Note
{
    QString id;
    QString title;
    QString body;
    QDateTime created;
    QDateTime modified;

    QString displayTitle() const;
    QJsonObject toJson() const;
    static Note fromJson(const QJsonObject &json);
};