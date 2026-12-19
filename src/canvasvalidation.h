#pragma once

#include "anchor.h"
#include "canvasstore.h"

#include <QByteArray>
#include <QRectF>
#include <QStringList>

#include <functional>

// Headless Canvas contract verification: actual-byte Source identity,
// exact quote-checked evidence resolution and curated-snapshot validation.
// No widgets, dialogs, MainWindow or UI policy belongs in this module.
namespace CanvasValidation {

struct EvidenceResult
{
    bool ok = false;
    bool verified = false;
    QString kind;
    QString reason;
    QString quote;
    int page = -1;
    QRectF region;
    int start = -1;
    int end = -1;
    QByteArray blockId;
    int blockStart = 0;
    int blockEnd = 0;
    QRectF highlightRect;
    QString noteId;
    QString anchorId;
    QString sourceId;
    QString revision;
};

using AnchorLookup = std::function<bool(const QString &noteId, const QString &anchorId, Anchor *out)>;

bool verifyWorkSources(const CanvasWork &work, QStringList *errors = nullptr);
bool verifySourceObjects(const QVector<CanvasObject> &objects, QStringList *errors = nullptr);
EvidenceResult verifyEvidence(const CanvasWork &work, const CanvasLink &link,
                              const AnchorLookup &anchorLookup = {});
bool verifyAllEvidence(const CanvasWork &work, QStringList *errors = nullptr,
                       const AnchorLookup &anchorLookup = {});
QString evidenceStatusSuffix(const CanvasLink &link);
bool verifyCuratedSnapshot(const QByteArray &raw, const QString &kind,
                           const AnchorLookup &anchorLookup, QStringList *errors = nullptr);

struct CuratedSnapshotInput
{
    QString kind;  // "stage" | "alternative"
    QString label;
    QByteArray raw;
};

struct PublicationResult
{
    QStringList structuralErrors;
    QStringList sourceErrors;
    QStringList evidenceErrors;
    QStringList routeErrors;
    QStringList assetErrors;
    bool ok() const
    {
        return structuralErrors.isEmpty() && sourceErrors.isEmpty() && evidenceErrors.isEmpty()
            && routeErrors.isEmpty() && assetErrors.isEmpty();
    }
    QStringList allErrors() const
    {
        QStringList out;
        for (const auto &[phase, list] : QVector<QPair<QString, const QStringList *>>{
                 {QStringLiteral("structure"), &structuralErrors},
                 {QStringLiteral("source"), &sourceErrors},
                 {QStringLiteral("evidence"), &evidenceErrors},
                 {QStringLiteral("route"), &routeErrors},
                 {QStringLiteral("asset"), &assetErrors}}) {
            for (const QString &message : *list) out.append(phase + QStringLiteral(": ") + message);
        }
        return out;
    }
};

// One publication entry point: structural validity, Source bytes, evidence
// resolution, route status and asset completeness, each returned in its own
// phase bucket. Export/storage callers do not sequence individual services.
PublicationResult checkPublication(const CanvasWork &work, const AnchorLookup &anchorLookup,
                                   const QVector<CuratedSnapshotInput> &curated = {},
                                   const QStringList &publishedAssets = {});

} // namespace CanvasValidation
