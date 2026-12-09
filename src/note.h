#pragma once

#include <QDateTime>
#include <QHash>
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
    QHash<QString, SourceInfo> sourceInfo; // keyed by document path

    QString displayTitle() const;
    // Which anchors still have an [[anchor:N]] token in the body (0-based).
    // A plain scan, no regex: cheap enough to run on every edit.
    static QVector<bool> referencedAnchors(const QString &body, qsizetype anchorCount);
    // Markdown for a pinned quote: the quote as a link, [“text”](anchor:N).
    static QString anchorLink(int number, const QString &quote);
    // Rewrites legacy "[[anchor:N]] “…”" tokens as links. Returns true if changed.
    static bool migrateAnchorTokens(QString &body, const QVector<Anchor> &anchors);
    QJsonObject toJson() const;
    static Note fromJson(const QJsonObject &json);
};