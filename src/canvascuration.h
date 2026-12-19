#pragma once

#include "canvasstore.h"

#include "anchor.h"

#include <QByteArray>
#include <QDialog>
#include <QRectF>
#include <QString>
#include <QStringList>

#include <functional>

class CanvasWidget;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;

namespace CanvasCuration {

// Canonical native snapshots used by curated stages and alternatives.
QByteArray stageSnapshotBytes(const CanvasWork &canvas);
QByteArray normalizeStageSnapshotBytes(const QByteArray &raw, QString *error = nullptr);

struct AlternativePayload
{
    CanvasGroup group;
    QVector<CanvasObject> objects;
    QVector<CanvasLink> links;
};

QByteArray alternativeSnapshotBytes(const CanvasWork &canvas, const QString &groupId,
                                    QRectF *frame = nullptr, QString *error = nullptr);
bool parseAlternativeSnapshot(const QByteArray &bytes, AlternativePayload *out,
                              QString *error = nullptr);

// Build a preview mini-canvas containing either the live selected group or a
// retained alternative, translated so `fitRect` can be framed identically.
CanvasWork groupPreviewWork(const CanvasWork &live, const CanvasAlternative &alt,
                            const QByteArray &payload, bool selected,
                            QRectF *fitRect, QString *error = nullptr);

// Verify every source object against its recorded immutable SHA-256. Errors
// name the source (and prevent retired stages from resolving against replaced
// bytes). Used by comparison/process previews and Canvas export.
bool verifyWorkSources(const CanvasWork &work, QStringList *errors = nullptr);
bool verifyPayloadSources(const AlternativePayload &payload, QStringList *errors = nullptr);

struct EvidenceVerification
{
    bool ok = false;        // structurally valid and verifiable
    bool verified = false;  // exact anchor/region evidence (associations are loose)
    QString kind;           // association | anchor | region
    QString reason;
    QString quote;          // resolved anchor quote, if any
    int page = -1;
    QRectF region;
    // Resolved exact anchor locator (after character-checked AnchorResolver
    // resolution against the placed Source revision).
    int start = -1;
    int end = -1;
    QByteArray blockId;
    int blockStart = 0;
    int blockEnd = 0;
    QRectF highlightRect;   // PDF page points when geometry is available
    QString noteId;
    QString anchorId;
    QString sourceId;
    QString revision;
};

using AnchorLookup = std::function<bool(const QString &noteId, const QString &anchorId, Anchor *out)>;

// Evidence identity is separate from the camera that reveals it. Associations
// are valid loose links but never reported as verified evidence. Anchors are
// verified through the referenced note; visual regions are bound to the
// source's immutable revision.
EvidenceVerification verifyCanvasEvidence(const CanvasWork &work, const CanvasLink &link,
                                          const AnchorLookup &anchorLookup = {});
bool verifyAllCanvasEvidence(const CanvasWork &work, QStringList *errors = nullptr,
                             const AnchorLookup &anchorLookup = {});
QString evidenceStatusSuffix(const CanvasLink &link);

QString objectSummary(const CanvasObject &object);
QString alternativeStatusName(const QString &status);
QString stageRoleName(const QString &role);

} // namespace CanvasCuration

bool promptAlternativeMetadata(QWidget *parent, QString *name, QString *status,
                               QString *decision, bool *showInProcess,
                               const CanvasAlternative *existing = nullptr);
bool promptStageMetadata(QWidget *parent, QString *name, QString *role,
                         QString *decision, bool *showInProcess,
                         const CanvasStage *existing = nullptr);

class AlternativeCompareDialog : public QDialog
{
public:
    ~AlternativeCompareDialog() override;
    AlternativeCompareDialog(const CanvasWork &live, const QString &canvasId,
                             CanvasStore *store, const QString &initialAlternativeId,
                             bool allowPromote,
                             std::function<bool(const QString &, QString *error)> promote,
                             QWidget *parent = nullptr);

private:
    struct Private;
    Private *d = nullptr;
};

class CanvasProcessDialog : public QDialog
{
public:
    ~CanvasProcessDialog() override;
    CanvasProcessDialog(const CanvasWork &canvas, const QString &canvasId,
                        CanvasStore *store,
                        std::function<void(const QString &, int, const QRectF &)> followSource,
                        QWidget *parent = nullptr);

private:
    struct Private;
    Private *d = nullptr;
};

class StageManagerDialog : public QDialog
{
public:
    ~StageManagerDialog() override;
    StageManagerDialog(CanvasWidget *canvas, std::function<void()> openHistory,
                       QWidget *parent = nullptr);

private:
    struct Private;
    Private *d = nullptr;
};
