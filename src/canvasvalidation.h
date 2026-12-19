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

} // namespace CanvasValidation
