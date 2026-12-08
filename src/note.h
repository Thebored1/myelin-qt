#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include "anchor.h"

struct Note
{
    QString id;
    QString title;
    QString body;
    QDateTime created;
    QDateTime modified;
    QVector<QString> documents;
    QVector<Anchor> anchors;

    QString displayTitle() const;
    QJsonObject toJson() const;
    static Note fromJson(const QJsonObject &json);
};