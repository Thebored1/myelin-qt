#pragma once

#include "canvasstore.h"

#include "anchor.h"
#include "canvasvalidation.h"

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

using EvidenceVerification = CanvasValidation::EvidenceResult;
using AnchorLookup = CanvasValidation::AnchorLookup;
using CanvasValidation::verifyAllEvidence;
using CanvasValidation::verifyCuratedSnapshot;
using CanvasValidation::verifyEvidence;
using CanvasValidation::verifyWorkSources;
using CanvasValidation::evidenceStatusSuffix;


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

// UI/workflow adapter: payload verification delegates to the headless
// CanvasValidation service.
bool verifyPayloadSources(const AlternativePayload &payload, QStringList *errors = nullptr);

QString objectSummary(const CanvasObject &object);QString objectSummary(const CanvasObject &object);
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
