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
    // Which anchors (by position in `anchors`) have their ID linked from the
    // body. A plain scan, no regex: cheap enough to run on every edit.
    static QVector<bool> referencedAnchors(const QString &body, const QVector<Anchor> &anchors);
    // Markdown for a pinned quote: the quote as a link, [“text”](anchor:ID).
    static QString anchorLink(const QString &id, const QString &quote);
    // A short ID not used by any anchor in `anchors`.
    static QString newAnchorId(const QVector<Anchor> &anchors);
    // Positions of the anchor pieces with this ID, in order.
    static QVector<int> anchorIndices(const QVector<Anchor> &anchors, const QString &id);
    // One-time upgrade: give every anchor an ID and rewrite numbered links
    // (anchor:N, legacy [[anchor:N]]) to anchor:ID. True if anything changed.
    static bool migrateToAnchorIds(Note &note);
    // Rewrites legacy "[[anchor:N]] “…”" tokens as links. Returns true if changed.
    static bool migrateAnchorTokens(QString &body, const QVector<Anchor> &anchors);
    // Character run allowed in an anchor ID.
    static bool isAnchorIdChar(QChar c) { return (c >= QLatin1Char('a') && c <= QLatin1Char('z')) || c.isDigit(); }
    QJsonObject toJson() const;
    static Note fromJson(const QJsonObject &json);
};