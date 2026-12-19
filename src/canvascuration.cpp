#include "canvascuration.h"

#include "anchor.h"

#include "canvasvisuals.h"
#include "canvaswidget.h"
#include <QTextDocument>
#include <QPdfSelection>
#include <QPdfDocument>
#include "sourceblock.h"
#include "theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QUuid>

#include <algorithm>
#include <functional>

namespace {

QRectF boundsOf(const QVector<CanvasObject> &objects)
{
    QRectF bounds;
    bool any = false;
    for (const CanvasObject &object : objects) {
        const QRectF b = object.bounds();
        if (b.width() <= 0 || b.height() <= 0) continue;
        bounds = any ? bounds.united(b) : b;
        any = true;
    }
    return bounds;
}

bool isKnownKind(const QString &kind)
{
    return kind == QLatin1String("text") || kind == QLatin1String("label")
        || kind == QLatin1String("source") || kind == QLatin1String("shape")
        || kind == QLatin1String("connector") || kind == QLatin1String("visual");
}

class PreviewCanvasWidget : public CanvasWidget
{
public:
    explicit PreviewCanvasWidget(QWidget *parent = nullptr)
        : CanvasWidget(parent)
    {
    }
    void setFitRect(const QRectF &rect)
    {
        m_fitRect = rect;
        if (isVisible() && !m_fitRect.isEmpty()) {
            fitWorldRect(m_fitRect);
        }
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        CanvasWidget::resizeEvent(event);
        if (!m_fitRect.isEmpty()) fitWorldRect(m_fitRect);
    }

private:
    QRectF m_fitRect;
};

QDialogButtonBox *okCancel(QDialog *dialog)
{
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return buttons;
}

} // namespace

namespace CanvasCuration {

QByteArray stageSnapshotBytes(const CanvasWork &canvas)
{
    CanvasWork copy = canvas;
    copy.stages.clear();
    copy.alternatives.clear();
    QJsonObject object = copy.toJson();
    object.remove(QStringLiteral("modified"));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray normalizeStageSnapshotBytes(const QByteArray &raw, QString *error)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("The selected revision is not a canvas snapshot.");
        return {};
    }
    CanvasWork work = CanvasWork::fromJson(doc.object());
    work.stages.clear();
    work.alternatives.clear();
    QJsonObject object = work.toJson();
    object.remove(QStringLiteral("modified"));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray alternativeSnapshotBytes(const CanvasWork &canvas, const QString &groupId,
                                    QRectF *frame, QString *error)
{
    const CanvasGroup *group = nullptr;
    for (const CanvasGroup &candidate : canvas.groups) {
        if (candidate.id == groupId) { group = &candidate; break; }
    }
    if (!group) {
        if (error) *error = QStringLiteral("The selected group no longer exists.");
        return {};
    }
    QSet<QString> memberIds;
    QVector<CanvasObject> members;
    for (const QString &id : group->objectIds) {
        if (memberIds.contains(id)) continue;
        for (const CanvasObject &object : canvas.objects) {
            if (object.id == id) {
                memberIds.insert(id);
                members.append(object);
                break;
            }
        }
    }
    if (members.isEmpty()) {
        if (error) *error = QStringLiteral("The selected group has no objects.");
        return {};
    }
    const QRectF bounds = boundsOf(members);
    const QPointF origin = bounds.isNull() ? QPointF(0, 0) : bounds.topLeft();
    const qreal width = bounds.isNull() ? 320.0 : bounds.width();
    const qreal height = bounds.isNull() ? 220.0 : bounds.height();
    if (frame) *frame = QRectF(-16, -16, width + 32, height + 32);

    QJsonArray objectArray;
    for (CanvasObject object : members) {
        object.x -= origin.x();
        object.y -= origin.y();
        objectArray.append(object.toJson());
    }
    QJsonArray linkArray;
    CanvasGroup snapshotGroup;
    snapshotGroup.id = group->id;
    snapshotGroup.name = group->name;
    for (const CanvasObject &object : members) snapshotGroup.objectIds.append(object.id);
    for (const CanvasLink &link : canvas.links) {
        const bool inGroup = group->linkIds.contains(link.id)
            || (memberIds.contains(link.fromId) && memberIds.contains(link.toId));
        if (!inGroup) continue;
        linkArray.append(link.toJson());
        snapshotGroup.linkIds.append(link.id);
    }
    const QJsonObject payload{
        {QStringLiteral("format"), 1},
        {QStringLiteral("kind"), QStringLiteral("alternative")},
        {QStringLiteral("group"), snapshotGroup.toJson()},
        {QStringLiteral("objects"), objectArray},
        {QStringLiteral("links"), linkArray},
    };
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

bool parseAlternativeSnapshot(const QByteArray &bytes, AlternativePayload *out, QString *error)
{
    if (!out) return false;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("The retained alternative snapshot is corrupt.");
        return false;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("kind")).toString() != QLatin1String("alternative")) {
        if (error) *error = QStringLiteral("The retained snapshot is not an alternative.");
        return false;
    }
    AlternativePayload parsed;
    parsed.group = CanvasGroup::fromJson(root.value(QStringLiteral("group")).toObject());
    if (parsed.group.id.isEmpty()) {
        if (error) *error = QStringLiteral("The retained alternative has no group.");
        return false;
    }
    QSet<QString> ids;
    for (const QJsonValue &value : root.value(QStringLiteral("objects")).toArray()) {
        CanvasObject object = CanvasObject::fromJson(value.toObject());
        if (object.id.isEmpty() || !isKnownKind(object.kind)) continue;
        if (object.kind == QLatin1String("source") && object.sourcePath.isEmpty()) continue;
        if (ids.contains(object.id)) continue;
        ids.insert(object.id);
        parsed.objects.append(object);
    }
    if (parsed.objects.isEmpty()) {
        if (error) *error = QStringLiteral("The retained alternative contains no objects.");
        return false;
    }
    for (const QJsonValue &value : root.value(QStringLiteral("links")).toArray()) {
        CanvasLink link = CanvasLink::fromJson(value.toObject());
        if (link.id.isEmpty()) link.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (ids.contains(link.fromId) && ids.contains(link.toId)) parsed.links.append(link);
    }
    *out = parsed;
    return true;
}

CanvasWork groupPreviewWork(const CanvasWork &live, const CanvasAlternative &alt,
                            const QByteArray &payload, bool selected,
                            QRectF *fitRect, QString *error)
{
    CanvasWork work;
    work.id.clear();
    work.title = alt.displayName();
    QRectF frame = alt.frame;
    if (frame.width() <= 0 || frame.height() <= 0) frame = QRectF(0, 0, 320, 220);

    QVector<CanvasObject> objects;
    QVector<CanvasLink> links;
    QPointF origin(0, 0);
    QSet<QString> ids;
    if (selected) {
        const CanvasGroup *group = nullptr;
        for (const CanvasGroup &candidate : live.groups) {
            if (candidate.id == alt.groupId) { group = &candidate; break; }
        }
        if (!group) {
            if (error) *error = QStringLiteral("The group for this alternative no longer exists.");
            return {};
        }
        for (const QString &id : group->objectIds) {
            for (const CanvasObject &object : live.objects) {
                if (object.id == id) {
                    objects.append(object);
                    ids.insert(id);
                    break;
                }
            }
        }
        if (objects.isEmpty()) {
            if (error) *error = QStringLiteral("The live group has no objects to compare.");
            return {};
        }
        const QRectF bounds = boundsOf(objects);
        if (!bounds.isNull()) origin = bounds.topLeft();
        for (const CanvasLink &link : live.links) {
            if (group->linkIds.contains(link.id) || (ids.contains(link.fromId) && ids.contains(link.toId))) {
                links.append(link);
            }
        }
    } else {
        AlternativePayload parsed;
        if (!parseAlternativeSnapshot(payload, &parsed, error)) return {};
        objects = parsed.objects;
        links = parsed.links;
        for (const CanvasObject &object : objects) ids.insert(object.id);
    }

    const QPointF offset(CanvasWork::kWidth / 2.0 - frame.center().x(), 320.0 - frame.center().y());
    for (CanvasObject object : std::as_const(objects)) {
        CanvasObject copy = object;
        copy.x = copy.x - origin.x() + offset.x();
        copy.y = copy.y - origin.y() + offset.y();
        work.objects.append(copy);
        if (!copy.sourcePath.isEmpty() && !work.sources.contains(copy.sourcePath)) {
            work.sources.append(copy.sourcePath);
        }
    }
    for (const CanvasLink &link : std::as_const(links)) {
        if (ids.contains(link.fromId) && ids.contains(link.toId)) work.links.append(link);
    }
    if (fitRect) *fitRect = frame.translated(offset);
    return work;
}

QString alternativeStatusName(const QString &status)
{
    if (status == QLatin1String("exploration")) return QStringLiteral("Exploration");
    if (status == QLatin1String("candidate")) return QStringLiteral("Candidate");
    if (status == QLatin1String("selected")) return QStringLiteral("Selected");
    return QStringLiteral("Rejected");
}

QString stageRoleName(const QString &role)
{
    if (role == QLatin1String("draft")) return QStringLiteral("Draft");
    if (role == QLatin1String("final")) return QStringLiteral("Final");
    return QStringLiteral("Process");
}

bool verifyWorkSources(const CanvasWork &work, QStringList *errors)
{
    bool ok = true;
    QSet<QString> reported;
    auto fail = [&](const QString &message, const QString &path) {
        ok = false;
        if (reported.contains(path)) return;
        reported.insert(path);
        if (errors) errors->append(message);
    };
    for (const CanvasObject &object : work.objects) {
        if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
        const QString path = object.sourcePath;
        const QFileInfo info(path);
        const QByteArray manifest = work.sourceHashes.value(path);
        const QByteArray recorded = object.sourceSha256.size() == 32
            ? object.sourceSha256 : manifest;
        if (manifest.size() == 32 && object.sourceSha256.size() == 32
            && manifest != object.sourceSha256) {
            fail(QStringLiteral("Source identity mismatch between manifest and object: %1")
                     .arg(info.fileName()), path);
            continue;
        }
        if (recorded.size() != 32) {
            fail(QStringLiteral("Source has no recorded SHA-256 identity: %1").arg(info.fileName()), path);
            continue;
        }
        if (!info.isFile()) {
            fail(QStringLiteral("Source file is missing: %1").arg(info.fileName()), path);
            continue;
        }
        const QString hex = QString::fromLatin1(recorded.toHex());
        if (object.sourceRevision.isEmpty() || object.sourceRevision != hex) {
            fail(QStringLiteral("Source revision does not match recorded revision: %1")
                     .arg(info.fileName()), path);
            continue;
        }
        if (object.sourceId.isEmpty()) {
            fail(QStringLiteral("Source has no Source-library identity: %1").arg(info.fileName()), path);
            continue;
        }
        const QByteArray actual = AnchorResolver::fileSha256(path);
        if (actual.size() != 32) {
            fail(QStringLiteral("Source could not be hashed: %1").arg(info.fileName()), path);
        } else if (actual != recorded) {
            fail(QStringLiteral("Source bytes changed since recorded: %1").arg(info.fileName()), path);
        }
    }
    return ok;
}

bool verifyPayloadSources(const AlternativePayload &payload, QStringList *errors)
{
    CanvasWork temporary;
    temporary.objects = payload.objects;
    for (const CanvasObject &object : payload.objects) {
        if (object.kind == QLatin1String("source") && object.sourcePath.size() > 0) {
            const QString path = object.sourcePath;
            if (!temporary.sourceHashes.contains(path)) {
                temporary.sourceHashes.insert(path, object.sourceSha256);
            }
        }
    }
    return verifyWorkSources(temporary, errors);
}

namespace {
// Page text from the actual placed Source bytes, using the same offset
// authority as anchors: QtPdf page text for PDFs, displayed/plain text for
// other native source formats.
QString placedSourcePageText(const CanvasObject &source, int page, QPdfDocument **outPdf,
                             QString *error)
{
    if (outPdf) *outPdf = nullptr;
    const QFileInfo info(source.sourcePath);
    const QString suffix = info.suffix().toLower();
    if (suffix == QLatin1String("pdf")) {
        if (!info.isFile()) {
            if (error) *error = QStringLiteral("placed Source file is missing");
            return {};
        }
        QPdfDocument *pdf = new QPdfDocument;
        if (pdf->load(source.sourcePath) != QPdfDocument::Error::None || pdf->pageCount() <= 0) {
            delete pdf;
            if (error) *error = QStringLiteral("placed Source PDF could not be opened");
            return {};
        }
        if (page < 0 || page >= pdf->pageCount()) {
            delete pdf;
            if (error) *error = QStringLiteral("anchor page %1 is outside the placed Source").arg(page + 1);
            return {};
        }
        const QString text = pdf->getAllText(page).text();
        if (outPdf) *outPdf = pdf;
        else delete pdf;
        return text;
    }
    if (page != 0) {
        if (error) *error = QStringLiteral("text anchors must point to page 1");
        return {};
    }
    bool plain = false;
    const QString content = SourceBlockExtractor::sourceContent(source.sourcePath, &plain);
    if (content.isNull()) {
        if (error) *error = QStringLiteral("placed Source text could not be loaded");
        return {};
    }
    if (plain) return content;
    QTextDocument doc;
    doc.setHtml(content);
    return doc.toPlainText();
}
} // namespace

EvidenceVerification verifyCanvasEvidence(const CanvasWork &work, const CanvasLink &link,
                                          const AnchorLookup &anchorLookup)
{
    EvidenceVerification out;
    out.kind = link.evidenceKind.isEmpty() ? QStringLiteral("association") : link.evidenceKind;
    const CanvasObject *from = nullptr;
    const CanvasObject *to = nullptr;
    for (const CanvasObject &object : work.objects) {
        if (object.id == link.fromId) from = &object;
        if (object.id == link.toId) to = &object;
    }
    if (!from || !to) {
        out.reason = QStringLiteral("link endpoints are missing");
        return out;
    }
    if (!(from->isTextLike() || from->kind == QLatin1String("visual"))
        || to->kind != QLatin1String("source")) {
        out.reason = QStringLiteral("link must connect a claim (text/visual) to a Source");
        return out;
    }
    if (out.kind == QLatin1String("association")) {
        out.ok = true;
        out.verified = false;
        out.reason = QStringLiteral("loose whole-object association (not verified evidence)");
        return out;
    }
    if (out.kind != QLatin1String("anchor") && out.kind != QLatin1String("region")) {
        out.reason = QStringLiteral("unknown evidence kind");
        return out;
    }
    const QString sourceHex = to->sourceSha256.size() == 32
        ? QString::fromLatin1(to->sourceSha256.toHex()) : QString();
    if (sourceHex.isEmpty()) {
        out.reason = QStringLiteral("placed Source has no immutable revision hash");
        return out;
    }
    if (link.evidenceRevision.isEmpty()) {
        out.reason = QStringLiteral("evidence has no source revision");
        return out;
    }
    if (link.evidenceRevision != sourceHex) {
        out.reason = QStringLiteral("evidence revision does not match the placed Source revision");
        return out;
    }
    if (!link.evidenceSourceId.isEmpty() && !to->sourceId.isEmpty()
        && link.evidenceSourceId != to->sourceId) {
        out.reason = QStringLiteral("evidence Source-library identity does not match the placed Source");
        return out;
    }
    if (out.kind == QLatin1String("anchor")) {
        if (link.evidenceNoteId.isEmpty() || link.evidenceAnchorId.isEmpty()) {
            out.reason = QStringLiteral("anchor evidence lacks note/anchor identity");
            return out;
        }
        if (!anchorLookup) {
            out.reason = QStringLiteral("note anchor %1 cannot be resolved in this context")
                             .arg(link.evidenceAnchorId);
            return out;
        }
        Anchor anchor;
        if (!anchorLookup(link.evidenceNoteId, link.evidenceAnchorId, &anchor)) {
            out.reason = QStringLiteral("note anchor %1 was not found in the referenced note")
                             .arg(link.evidenceAnchorId);
            return out;
        }
        if (anchor.sourceSha256 != to->sourceSha256) {
            out.reason = QStringLiteral("note anchor %1 refers to a different source revision")
                             .arg(link.evidenceAnchorId);
            return out;
        }
        // Resolve against the placed revision's actual text and require the
        // exact characters at the recorded offsets. A matching hash plus an
        // unchecked start/end is not verified evidence.
        QPdfDocument *pdf = nullptr;
        QString textError;
        const QString pageText = placedSourcePageText(*to, int(anchor.page), &pdf, &textError);
        if (!textError.isEmpty()) {
            delete pdf;
            out.reason = textError;
            return out;
        }
        const ResolveResult resolved = AnchorResolver::resolve(anchor, pageText, to->sourceSha256);
        if (resolved.status != AnchorStatus::Exact) {
            delete pdf;
            out.reason = QStringLiteral("anchor characters do not match at the recorded offsets in "
                                        "the placed Source (status: %1)")
                             .arg(anchorStatusName(resolved.status));
            return out;
        }
        if (resolved.anchor.text != anchor.text
            || resolved.anchor.page != anchor.page
            || resolved.anchor.start != anchor.start
            || resolved.anchor.end != anchor.end) {
            delete pdf;
            out.reason = QStringLiteral("anchor resolution did not preserve the exact locator");
            return out;
        }
        out.ok = true;
        out.verified = true;
        out.quote = resolved.anchor.text;
        out.page = int(resolved.anchor.page);
        out.start = int(resolved.anchor.start);
        out.end = int(resolved.anchor.end);
        out.blockId = resolved.anchor.blockId;
        out.blockStart = int(resolved.anchor.blockStart);
        out.blockEnd = int(resolved.anchor.blockEnd);
        out.noteId = link.evidenceNoteId;
        out.anchorId = link.evidenceAnchorId;
        out.sourceId = to->sourceId;
        out.revision = sourceHex;
        if (pdf) {
            const int length = out.end - out.start;
            const QPdfSelection selection = pdf->getSelectionAtIndex(out.page, out.start, length);
            QRectF bounds;
            for (const QPolygonF &polygon : selection.bounds()) {
                const QRectF r = polygon.boundingRect();
                if (r.isEmpty()) continue;
                bounds = bounds.isEmpty() ? r : bounds.united(r);
            }
            out.highlightRect = bounds;
            delete pdf;
        }
        out.reason = QStringLiteral("verified note anchor at the exact characters");
        return out;
    }
    // Visual-region locator.
    if (link.evidencePage < 0
        || (link.evidenceRegion.isEmpty() && link.evidencePolygon.size() < 3)) {
        out.reason = QStringLiteral("visual-region evidence lacks a page and region geometry");
        return out;
    }
    if (!link.evidenceRegion.isEmpty()
        && (link.evidenceRegion.width() <= 0 || link.evidenceRegion.height() <= 0)) {
        out.reason = QStringLiteral("visual-region evidence has invalid dimensions");
        return out;
    }
    const QFileInfo sourceInfo(to->sourcePath);
    if (sourceInfo.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0) {
        QPdfDocument pdf;
        if (!sourceInfo.isFile() || pdf.load(to->sourcePath) != QPdfDocument::Error::None
            || pdf.pageCount() <= 0) {
            out.reason = QStringLiteral("placed Source PDF could not be opened for region verification");
            return out;
        }
        if (link.evidencePage < 0 || link.evidencePage >= pdf.pageCount()) {
            out.reason = QStringLiteral("visual-region page %1 is outside the placed Source")
                             .arg(link.evidencePage + 1);
            return out;
        }
        const QSizeF pageSize = pdf.pagePointSize(link.evidencePage);
        if (!link.evidenceRegion.isEmpty() && pageSize.width() > 0 && pageSize.height() > 0
            && !QRectF(QPointF(0, 0), pageSize).intersects(link.evidenceRegion)) {
            out.reason = QStringLiteral("visual-region geometry lies outside the placed Source page");
            return out;
        }
    } else if (link.evidencePage != 0) {
        out.reason = QStringLiteral("non-PDF Source regions must point to page 1");
        return out;
    }
    out.ok = true;
    out.verified = true;
    out.page = link.evidencePage;
    out.region = link.evidenceRegion;
    out.highlightRect = link.evidenceRegion;
    out.sourceId = to->sourceId;
    out.revision = sourceHex;
    out.reason = QStringLiteral("verified visual region on page %1").arg(link.evidencePage + 1);
    return out;
}

bool verifyAllCanvasEvidence(const CanvasWork &work, QStringList *errors,
                             const AnchorLookup &anchorLookup)
{
    bool ok = true;
    for (const CanvasLink &link : work.links) {
        const EvidenceVerification evidence = verifyCanvasEvidence(work, link, anchorLookup);
        if (evidence.ok) continue;
        ok = false;
        if (errors) {
            errors->append(QStringLiteral("Link %1 (%2): %3")
                               .arg(link.id,
                                    link.label.isEmpty() ? QStringLiteral("supports") : link.label,
                                    evidence.reason));
        }
    }
    return ok;
}

QString evidenceStatusSuffix(const CanvasLink &link)
{
    if (link.evidenceKind == QLatin1String("anchor")) return QStringLiteral("anchor");
    if (link.evidenceKind == QLatin1String("region")) return QStringLiteral("region");
    return QStringLiteral("association");
}

QString objectSummary(const CanvasObject &object)
{
    QString out = QStringLiteral("%1 · %2×%3 at (%4, %5)")
                      .arg(object.kind)
                      .arg(qRound(object.w))
                      .arg(qRound(object.h))
                      .arg(qRound(object.x))
                      .arg(qRound(object.y));
    if (object.isTextLike()) {
        out.prepend(QStringLiteral("“%1”\n").arg(object.text.simplified().left(120)));
        if (object.callout > 0) out += QStringLiteral("\nCallout #%1").arg(object.callout);
    } else if (object.kind == QLatin1String("source")) {
        out = QStringLiteral("Live source: %1 · page %2")
                  .arg(QFileInfo(object.sourcePath).fileName())
                  .arg(object.page + 1);
        if (!object.sourceRect.isEmpty()) {
            out += QStringLiteral(" · region (%1, %2, %3×%4)")
                       .arg(object.sourceRect.x(), 0, 'f', 1)
                       .arg(object.sourceRect.y(), 0, 'f', 1)
                       .arg(object.sourceRect.width(), 0, 'f', 1)
                       .arg(object.sourceRect.height(), 0, 'f', 1);
        } else {
            out += QStringLiteral(" · whole source");
        }
        if (object.mask != QLatin1String("none")) out += QStringLiteral(" · mask %1").arg(object.mask);
        if (object.grayscale) out += QStringLiteral(" · grayscale");
        out += QStringLiteral("\n%1").arg(object.sourcePath);
    } else if (object.kind == QLatin1String("shape")) {
        out = QStringLiteral("Vector shape: %1 · %2×%3 at (%4, %5)")
                  .arg(object.shape).arg(qRound(object.w)).arg(qRound(object.h))
                  .arg(qRound(object.x)).arg(qRound(object.y));
        if (object.strokeWidth > 0) out += QStringLiteral(" · stroke %1").arg(object.strokeWidth);
    } else if (object.kind == QLatin1String("connector")) {
        out = object.fromId.isEmpty() || object.toId.isEmpty()
            ? QStringLiteral("Connector: free points (%1)").arg(object.points.size())
            : QStringLiteral("Connector: %1 → %2").arg(object.fromId, object.toId);
    } else if (object.kind == QLatin1String("visual")) {
        out = QStringLiteral("Structured visual: %1 · data keys: %2 · recipe keys: %3")
                  .arg(object.visualKind)
                  .arg(object.data.keys().join(QStringLiteral(", ")))
                  .arg(object.recipe.keys().join(QStringLiteral(", ")));
    }
    return out;
}

} // namespace CanvasCuration

bool promptAlternativeMetadata(QWidget *parent, QString *name, QString *status,
                               QString *decision, bool *showInProcess,
                               const CanvasAlternative *existing)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(existing ? QObject::tr("Edit alternative") : QObject::tr("Retain alternative"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *nameEdit = new QLineEdit(existing ? existing->name : QString(), &dialog);
    nameEdit->setPlaceholderText(QObject::tr("Shot 4 — rejected wide framing"));
    auto *statusBox = new QComboBox(&dialog);
    for (const QString &value : {QStringLiteral("rejected"), QStringLiteral("exploration"),
                                 QStringLiteral("candidate")}) {
        statusBox->addItem(CanvasCuration::alternativeStatusName(value), value);
    }
    if (existing) {
        const int index = statusBox->findData(existing->status);
        if (index >= 0) statusBox->setCurrentIndex(index);
    }
    auto *decisionEdit = new QPlainTextEdit(existing ? existing->decision : QString(), &dialog);
    decisionEdit->setPlaceholderText(QObject::tr("Why was this framing rejected or retained?"));
    decisionEdit->setFixedHeight(100);
    auto *showCheck = new QCheckBox(QObject::tr("Show in reader process view"), &dialog);
    showCheck->setChecked(existing ? existing->showInProcess : true);
    form->addRow(QObject::tr("Name"), nameEdit);
    form->addRow(QObject::tr("Status"), statusBox);
    form->addRow(QObject::tr("Decision"), decisionEdit);
    form->addRow(QString(), showCheck);
    auto *hint = new QLabel(
        QObject::tr("The live group stays selected. This retains its native objects and their "
                    "framing as a comparable alternative; nothing is flattened."), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    layout->addWidget(okCancel(&dialog));
    if (dialog.exec() != QDialog::Accepted) return false;
    if (name) *name = nameEdit->text();
    if (status) *status = statusBox->currentData().toString();
    if (decision) *decision = decisionEdit->toPlainText();
    if (showInProcess) *showInProcess = showCheck->isChecked();
    return true;
}

bool promptStageMetadata(QWidget *parent, QString *name, QString *role,
                         QString *decision, bool *showInProcess,
                         const CanvasStage *existing)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(existing ? QObject::tr("Edit stage") : QObject::tr("Capture stage"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *nameEdit = new QLineEdit(existing ? existing->name : QString(), &dialog);
    nameEdit->setPlaceholderText(QObject::tr("Draft 2 — panel rhythm"));
    auto *roleBox = new QComboBox(&dialog);
    for (const QString &value : {QStringLiteral("process"), QStringLiteral("draft"),
                                 QStringLiteral("final")}) {
        roleBox->addItem(CanvasCuration::stageRoleName(value), value);
    }
    if (existing) {
        const int index = roleBox->findData(existing->role);
        if (index >= 0) roleBox->setCurrentIndex(index);
    }
    auto *decisionEdit = new QPlainTextEdit(existing ? existing->decision : QString(), &dialog);
    decisionEdit->setPlaceholderText(QObject::tr("What changed or was decided at this stage?"));
    decisionEdit->setFixedHeight(100);
    auto *showCheck = new QCheckBox(QObject::tr("Show in reader process view"), &dialog);
    showCheck->setChecked(existing ? existing->showInProcess : true);
    form->addRow(QObject::tr("Name"), nameEdit);
    form->addRow(QObject::tr("Role"), roleBox);
    form->addRow(QObject::tr("Decision"), decisionEdit);
    form->addRow(QString(), showCheck);
    layout->addWidget(okCancel(&dialog));
    if (dialog.exec() != QDialog::Accepted) return false;
    if (name) *name = nameEdit->text();
    if (role) *role = roleBox->currentData().toString();
    if (decision) *decision = decisionEdit->toPlainText();
    if (showInProcess) *showInProcess = showCheck->isChecked();
    return true;
}

struct AlternativeCompareDialog::Private {};
AlternativeCompareDialog::~AlternativeCompareDialog() { delete d; }

AlternativeCompareDialog::AlternativeCompareDialog(
    const CanvasWork &live, const QString &canvasId, CanvasStore *store,
    const QString &initialAlternativeId, bool allowPromote,
    std::function<bool(const QString &, QString *error)> promote, QWidget *parent)
    : QDialog(parent)
    , d(new Private)
{
    setWindowTitle(tr("Compare alternatives"));
    resize(920, 620);
    auto *root = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    top->addWidget(new QLabel(tr("Alternative"), this));
    auto *combo = new QComboBox(this);
    for (const CanvasAlternative &alt : live.alternatives) {
        combo->addItem(QStringLiteral("%1 · %2").arg(alt.displayName(),
                                                     CanvasCuration::alternativeStatusName(alt.status)),
                       alt.id);
    }
    const int initial = initialAlternativeId.isEmpty() ? 0 : combo->findData(initialAlternativeId);
    if (initial >= 0) combo->setCurrentIndex(initial);
    top->addWidget(combo, 1);
    root->addLayout(top);

    auto *panes = new QHBoxLayout;
    auto makePane = [this, panes](const QString &title, QLabel **captionOut, PreviewCanvasWidget **viewOut) {
        auto *panel = new QWidget(this);
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *caption = new QLabel(title, panel);
        caption->setObjectName(QStringLiteral("Section"));
        layout->addWidget(caption);
        auto *view = new PreviewCanvasWidget(panel);
        view->setMinimumSize(280, 280);
        view->setMode(CanvasWidget::Mode::Read);
        view->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        layout->addWidget(view, 1);
        panes->addWidget(panel, 1);
        *captionOut = caption;
        *viewOut = view;
    };
    QLabel *selectedCaption = nullptr;
    QLabel *altCaption = nullptr;
    PreviewCanvasWidget *selectedView = nullptr;
    PreviewCanvasWidget *altView = nullptr;
    makePane(tr("Selected (live group)"), &selectedCaption, &selectedView);
    makePane(tr("Retained alternative"), &altCaption, &altView);
    root->addLayout(panes, 1);

    auto *decision = new QLabel(this);
    decision->setWordWrap(true);
    decision->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(decision);
    auto *errorLabel = new QLabel(this);
    errorLabel->setWordWrap(true);
    QPalette bad = errorLabel->palette();
    bad.setColor(QPalette::WindowText, Theme::Danger);
    errorLabel->setPalette(bad);
    root->addWidget(errorLabel);

    auto *buttons = new QHBoxLayout;
    auto *promoteButton = new QPushButton(tr("Promote to selected"), this);
    promoteButton->setEnabled(false);
    promoteButton->setVisible(allowPromote);
    buttons->addWidget(promoteButton);
    buttons->addStretch(1);
    auto *closeButton = new QPushButton(tr("Close"), this);
    buttons->addWidget(closeButton);
    root->addLayout(buttons);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);

    auto load = [=, this]() {
        errorLabel->clear();
        const QString id = combo->currentData().toString();
        const CanvasAlternative *alt = nullptr;
        for (const CanvasAlternative &candidate : live.alternatives) {
            if (candidate.id == id) { alt = &candidate; break; }
        }
        promoteButton->setEnabled(allowPromote && alt != nullptr);
        if (!alt || !store) {
            selectedView->setCanvas(CanvasWork());
            altView->setCanvas(CanvasWork());
            decision->setText(tr("No retained alternatives for this canvas yet."));
            return;
        }
        QString error;
        const QByteArray raw = store->readCuratedSnapshot(canvasId, alt->snapshot, &error);
        if (raw.isEmpty()) {
            errorLabel->setText(error);
            return;
        }
        CanvasCuration::AlternativePayload verifiedPayload;
        if (!CanvasCuration::parseAlternativeSnapshot(raw, &verifiedPayload, &error)) {
            errorLabel->setText(error);
            return;
        }
        QStringList sourceProblems;
        if (!CanvasCuration::verifyPayloadSources(verifiedPayload, &sourceProblems)) {
            errorLabel->setText(sourceProblems.join(QStringLiteral("; ")));
            selectedView->setCanvas(CanvasWork());
            altView->setCanvas(CanvasWork());
            promoteButton->setEnabled(false);
            return;
        }
        bool liveGroupExists = false;
        for (const CanvasGroup &group : live.groups) {
            if (group.id == alt->groupId) { liveGroupExists = true; break; }
        }
        QRectF selectedFit;
        QRectF altFit;
        const CanvasWork altWork = CanvasCuration::groupPreviewWork(
            live, *alt, raw, false, &altFit, &error);
        if (altWork.objects.isEmpty()) {
            selectedView->setCanvas(CanvasWork());
            altView->setCanvas(CanvasWork());
            promoteButton->setEnabled(false);
            errorLabel->setText(error);
            return;
        }
        QString selectedError;
        const CanvasWork selectedWork = CanvasCuration::groupPreviewWork(
            live, *alt, raw, true, &selectedFit, &selectedError);
        if (selectedWork.objects.isEmpty()) {
            selectedView->setCanvas(CanvasWork());
            selectedCaption->setText(tr("Selected (live group) — deleted"));
            errorLabel->setText(tr("The live selected group was deleted; the retained alternative "
                                   "remains inspectable and can still be exported."));
        } else {
            selectedView->setCanvas(selectedWork);
            selectedView->setFitRect(selectedFit);
            selectedCaption->setText(tr("Selected (live group)"));
        }
        altView->setCanvas(altWork);
        altView->setFitRect(altFit);
        promoteButton->setEnabled(allowPromote && liveGroupExists);
        altCaption->setText(tr("Retained alternative · %1 (%2)")
                                .arg(alt->displayName(),
                                     CanvasCuration::alternativeStatusName(alt->status)));
        decision->setText(alt->decision.isEmpty()
                              ? tr("No author explanation was recorded for this alternative.")
                              : alt->decision);
    };
    connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [load](int) { load(); });
    load();
    QTimer::singleShot(0, this, load);

    connect(promoteButton, &QPushButton::clicked, this, [=, this]() {
        const QString id = combo->currentData().toString();
        if (id.isEmpty() || !promote) return;
        QString error;
        if (promote(id, &error)) accept();
        else errorLabel->setText(error.isEmpty() ? tr("Could not promote that alternative.") : error);
    });
}

struct CanvasProcessDialog::Private {};
CanvasProcessDialog::~CanvasProcessDialog() { delete d; }

CanvasProcessDialog::CanvasProcessDialog(
    const CanvasWork &canvas, const QString &canvasId, CanvasStore *store,
    std::function<void(const QString &, int, const QRectF &)> followSource, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Process & construction — %1").arg(canvas.displayTitle()));
    resize(1100, 720);
    auto *root = new QVBoxLayout(this);
    auto *body = new QHBoxLayout;
    root->addLayout(body, 1);

    auto *list = new QListWidget(this);
    list->setMinimumWidth(280);
    list->setMaximumWidth(340);
    body->addWidget(list);
    auto *stack = new QStackedWidget(this);
    body->addWidget(stack, 1);

    auto addSection = [list](const QString &title) {
        auto *item = new QListWidgetItem(title, list);
        item->setFlags(Qt::NoItemFlags);
        QFont font = item->font();
        font.setBold(true);
        item->setFont(font);
    };
    addSection(tr("CONSTRUCTION · CURRENT WORK"));
    auto *workItem = new QListWidgetItem(tr("  Current work"), list);
    workItem->setData(Qt::UserRole, QStringLiteral("work"));
    const QVector<CanvasObject> &objects = canvas.objects;
    auto capitalized = [](QString text) {
        if (!text.isEmpty()) text[0] = text.at(0).toUpper();
        return text;
    };
    for (const CanvasObject &object : objects) {
        const QString label = object.isTextLike()
            ? (object.callout > 0
                   ? tr("      Callout %1 — “%2”").arg(object.callout).arg(object.text.simplified().left(34))
                   : tr("      Text — “%1”").arg(object.text.simplified().left(34)))
            : object.kind == QLatin1String("source")
                ? tr("      Source — %1, p.%2")
                      .arg(QFileInfo(object.sourcePath).fileName()).arg(object.page + 1)
            : object.kind == QLatin1String("visual")
                ? tr("      %1 visual").arg(capitalized(object.visualKind))
            : object.kind == QLatin1String("connector")
                ? tr("      Connector")
                : QStringLiteral("      %1").arg(capitalized(object.shape.isEmpty() ? object.kind
                                                                                   : object.shape));
        auto *item = new QListWidgetItem(label, list);
        item->setData(Qt::UserRole, QStringLiteral("object"));
        item->setData(Qt::UserRole + 1, object.id);
    }
    addSection(tr("CURATED STAGES"));
    int shownStages = 0;
    int hiddenStages = 0;
    for (const CanvasStage &stage : canvas.stages) {
        if (!stage.showInProcess) {
            ++hiddenStages;
            continue;
        }
        auto *item = new QListWidgetItem(
            QStringLiteral("  %1 · %2").arg(stage.displayName(),
                                             CanvasCuration::stageRoleName(stage.role)), list);
        item->setData(Qt::UserRole, QStringLiteral("stage"));
        item->setData(Qt::UserRole + 1, stage.id);
        ++shownStages;
    }
    auto addNote = [list](const QString &text, const QString &tip) {
        auto *item = new QListWidgetItem(text, list);
        item->setFlags(Qt::NoItemFlags); // explanatory, not selectable
        item->setForeground(Theme::TextMuted);
        item->setToolTip(tip);
    };
    if (shownStages == 0) {
        if (hiddenStages) {
            addNote(tr("  %n hidden from readers", nullptr, hiddenStages),
                    tr("Turn on “Show in reader process view” in Curate → Stages."));
        } else {
            addNote(tr("  None yet — Curate → Capture stage"),
                    tr("Capture the current canvas with Curate → Capture stage, or pin an "
                       "earlier revision from History → Pin as stage."));
        }
    } else if (hiddenStages) {
        addNote(tr("  + %n hidden from readers", nullptr, hiddenStages),
                tr("Hidden stages stay in the Work but are not shown or exported."));
    }
    addSection(tr("CURATED ALTERNATIVES"));
    int shownAlternatives = 0;
    int hiddenAlternatives = 0;
    for (const CanvasAlternative &alt : canvas.alternatives) {
        if (!alt.showInProcess) {
            ++hiddenAlternatives;
            continue;
        }
        auto *item = new QListWidgetItem(
            QStringLiteral("  %1 · %2").arg(alt.displayName(),
                                             CanvasCuration::alternativeStatusName(alt.status)), list);
        item->setData(Qt::UserRole, QStringLiteral("alternative"));
        item->setData(Qt::UserRole + 1, alt.id);
        ++shownAlternatives;
    }
    if (shownAlternatives == 0) {
        if (hiddenAlternatives) {
            addNote(tr("  %n hidden from readers", nullptr, hiddenAlternatives),
                    tr("Hidden alternatives stay in the Work but are not shown or exported."));
        } else {
            addNote(tr("  None yet — Curate → Retain selection"),
                    tr("Select a panel (or its objects), then Curate → Retain selection as "
                       "alternative, or right-click the selection."));
        }
    } else if (hiddenAlternatives) {
        addNote(tr("  + %n hidden from readers", nullptr, hiddenAlternatives),
                tr("Hidden alternatives stay in the Work but are not shown or exported."));
    }

    // Work / construction page.
    auto *workPage = new QWidget(this);
    auto *workLayout = new QVBoxLayout(workPage);
    workLayout->setContentsMargins(0, 0, 0, 0);
    auto *workPreview = new CanvasWidget(workPage);
    workPreview->setMode(CanvasWidget::Mode::Read);
    CanvasWork liveCopy = canvas;
    liveCopy.stages.clear();
    liveCopy.alternatives.clear();
    workPreview->setCanvas(liveCopy);
    connect(workPreview, &CanvasWidget::followSourceRequested, this,
            [followSource](const QString &path, int page, const QRectF &rect) {
                if (followSource) followSource(path, page, rect);
            });
    workLayout->addWidget(workPreview, 1);
    auto *workInfo = new QLabel(tr("Native construction: %1 objects · %2 groups · %3 views · %4 links")
                                    .arg(canvas.objects.size()).arg(canvas.groups.size())
                                    .arg(canvas.views.size()).arg(canvas.links.size()), workPage);
    workInfo->setWordWrap(true);
    workInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    workLayout->addWidget(workInfo);
    const int workPageIndex = stack->addWidget(workPage);

    // Stage page.
    auto *stagePage = new QWidget(this);
    auto *stageLayout = new QVBoxLayout(stagePage);
    stageLayout->setContentsMargins(0, 0, 0, 0);
    auto *stagePreview = new CanvasWidget(stagePage);
    stagePreview->setMode(CanvasWidget::Mode::Read);
    connect(stagePreview, &CanvasWidget::followSourceRequested, this,
            [followSource](const QString &path, int page, const QRectF &rect) {
                if (followSource) followSource(path, page, rect);
            });
    stageLayout->addWidget(stagePreview, 1);
    auto *stageInfo = new QLabel(stagePage);
    stageInfo->setWordWrap(true);
    stageInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stageLayout->addWidget(stageInfo);
    const int stagePageIndex = stack->addWidget(stagePage);

    // Alternative comparison page (read-only).
    auto *altPage = new QWidget(this);
    auto *altLayout = new QVBoxLayout(altPage);
    altLayout->setContentsMargins(0, 0, 0, 0);
    auto *altPanes = new QHBoxLayout;
    auto makeAltPane = [this, altPanes, altPage](QLabel **captionOut, PreviewCanvasWidget **viewOut) {
        auto *panel = new QWidget(altPage);
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *caption = new QLabel(panel);
        layout->addWidget(caption);
        auto *view = new PreviewCanvasWidget(panel);
        view->setMinimumSize(240, 260);
        view->setMode(CanvasWidget::Mode::Read);
        view->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        layout->addWidget(view, 1);
        altPanes->addWidget(panel, 1);
        *captionOut = caption;
        *viewOut = view;
    };
    QLabel *selectedCaption = nullptr;
    QLabel *altCaption = nullptr;
    PreviewCanvasWidget *selectedView = nullptr;
    PreviewCanvasWidget *altView = nullptr;
    makeAltPane(&selectedCaption, &selectedView);
    makeAltPane(&altCaption, &altView);
    altLayout->addLayout(altPanes, 1);
    auto *altInfo = new QLabel(altPage);
    altInfo->setWordWrap(true);
    altInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    altLayout->addWidget(altInfo);
    const int altPageIndex = stack->addWidget(altPage);

    connect(list, &QListWidget::currentItemChanged, this, [=, this](QListWidgetItem *item, QListWidgetItem *) {
        if (!item) return;
        const QString kind = item->data(Qt::UserRole).toString();
        const QString id = item->data(Qt::UserRole + 1).toString();
        if (kind == QLatin1String("work")) {
            workPreview->selectObjects({});
            if (!liveCopy.views.isEmpty()) workPreview->goToView(0, false);
            else workPreview->overview();
            workInfo->setText(tr("Native construction: %1 objects · %2 groups · %3 views · %4 links\n"
                                 "Select an object to inspect its editable structure.")
                                  .arg(canvas.objects.size()).arg(canvas.groups.size())
                                  .arg(canvas.views.size()).arg(canvas.links.size()));
            stack->setCurrentIndex(workPageIndex);
        } else if (kind == QLatin1String("object")) {
            const CanvasObject *object = nullptr;
            for (const CanvasObject &candidate : canvas.objects) {
                if (candidate.id == id) { object = &candidate; break; }
            }
            if (!object) return;
            QStringList details;
            details.append(CanvasCuration::objectSummary(*object));
            for (const CanvasGroup &group : canvas.groups) {
                if (group.objectIds.contains(id)) {
                    details.append(tr("Group: %1").arg(group.displayName()));
                    break;
                }
            }
            for (const CanvasLink &link : canvas.links) {
                if (link.fromId != id && link.toId != id) continue;
                const bool evidence = link.isVerifiedEvidence();
                details.append(evidence
                    ? tr("Evidence (%1): %2 — %3")
                          .arg(CanvasCuration::evidenceStatusSuffix(link), link.label, link.id)
                    : tr("Loose association (not verified evidence): %1 — %2")
                          .arg(link.label, link.id));
            }
            workPreview->selectObjects({id});
            const QRectF bounds = object->bounds().adjusted(-40, -40, 40, 40);
            if (bounds.width() > 0 && bounds.height() > 0) workPreview->fitWorldRect(bounds);
            workInfo->setText(details.join(QLatin1Char('\n')));
            stack->setCurrentIndex(workPageIndex);
        } else if (kind == QLatin1String("stage")) {
            const CanvasStage *stage = nullptr;
            for (const CanvasStage &candidate : canvas.stages) {
                if (candidate.id == id) { stage = &candidate; break; }
            }
            if (!stage) return;
            QString error;
            const QByteArray raw = store ? store->readCuratedSnapshot(canvasId, stage->snapshot, &error)
                                         : QByteArray();
            if (raw.isEmpty()) {
                stagePreview->setCanvas(CanvasWork());
                stageInfo->setText(error.isEmpty() ? tr("That stage snapshot could not be read.") : error);
            } else {
                const CanvasWork stageWork = CanvasWork::fromJson(
                    QJsonDocument::fromJson(raw).object());
                QStringList sourceProblems;
                if (!CanvasCuration::verifyWorkSources(stageWork, &sourceProblems)) {
                    stagePreview->setCanvas(CanvasWork());
                    stageInfo->setText(tr("This stage cannot be shown: %1")
                                           .arg(sourceProblems.join(QStringLiteral("; "))));
                } else {
                    stagePreview->setCanvas(stageWork);
                    stageInfo->setText(tr("%1 · %2%3")
                        .arg(stage->displayName(), CanvasCuration::stageRoleName(stage->role),
                             stage->decision.isEmpty() ? QString()
                                                       : QStringLiteral("\n") + stage->decision));
                }
            }
            stack->setCurrentIndex(stagePageIndex);
        } else if (kind == QLatin1String("alternative")) {
            const CanvasAlternative *alt = nullptr;
            for (const CanvasAlternative &candidate : canvas.alternatives) {
                if (candidate.id == id) { alt = &candidate; break; }
            }
            if (!alt) return;
            QString error;
            const QByteArray raw = store ? store->readCuratedSnapshot(canvasId, alt->snapshot, &error)
                                         : QByteArray();
            QRectF selectedFit;
            QRectF altFit;
            if (!raw.isEmpty()) {
                CanvasCuration::AlternativePayload verifiedPayload;
                if (!CanvasCuration::parseAlternativeSnapshot(raw, &verifiedPayload, &error)) {
                    altInfo->setText(error);
                } else {
                    QStringList sourceProblems;
                    if (!CanvasCuration::verifyPayloadSources(verifiedPayload, &sourceProblems)) {
                        error = sourceProblems.join(QStringLiteral("; "));
                        selectedView->setCanvas(CanvasWork());
                        altView->setCanvas(CanvasWork());
                        altInfo->setText(error);
                        stack->setCurrentIndex(altPageIndex);
                        return;
                    }
                }
            }
            const CanvasWork altWork = raw.isEmpty() ? CanvasWork()
                : CanvasCuration::groupPreviewWork(canvas, *alt, raw, false, &altFit, &error);
            if (altWork.objects.isEmpty()) {
                selectedView->setCanvas(CanvasWork());
                altView->setCanvas(CanvasWork());
                altInfo->setText(error.isEmpty() ? tr("That alternative could not be loaded.") : error);
            } else {
                QString selectedError;
                const CanvasWork selectedWork = CanvasCuration::groupPreviewWork(
                    canvas, *alt, raw, true, &selectedFit, &selectedError);
                if (selectedWork.objects.isEmpty()) {
                    selectedView->setCanvas(CanvasWork());
                    selectedCaption->setText(tr("Selected (live group) — deleted"));
                } else {
                    selectedView->setCanvas(selectedWork);
                    selectedView->setFitRect(selectedFit);
                    QTimer::singleShot(0, selectedView, [selectedView, selectedFit] {
                        selectedView->fitWorldRect(selectedFit);
                    });
                    selectedCaption->setText(tr("Selected (live group)"));
                }
                altView->setCanvas(altWork);
                altView->setFitRect(altFit);
                QTimer::singleShot(0, altView, [altView, altFit] {
                    altView->fitWorldRect(altFit);
                });
                altCaption->setText(tr("%1 · %2").arg(
                    CanvasCuration::alternativeStatusName(alt->status), alt->displayName()));
                QString info = alt->decision.isEmpty()
                    ? tr("No author explanation was recorded for this alternative.")
                    : alt->decision;
                if (selectedWork.objects.isEmpty()) {
                    info += tr("\nThe live selected group was deleted; the retained alternative "
                               "remains inspectable here.");
                }
                altInfo->setText(info);
            }
            stack->setCurrentIndex(altPageIndex);
        }
    });

    auto *bottom = new QHBoxLayout;
    bottom->addStretch(1);
    auto *backButton = new QPushButton(tr("← Back to Work"), this);
    bottom->addWidget(backButton);
    root->addLayout(bottom);
    connect(backButton, &QPushButton::clicked, this, &QDialog::reject);

    list->setCurrentRow(1); // Current Work (row 0 is the section header)
}

struct StageManagerDialog::Private {};
StageManagerDialog::~StageManagerDialog() { delete d; }

StageManagerDialog::StageManagerDialog(CanvasWidget *canvas, std::function<void()> openHistory,
                                       QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Stages — curated process"));
    resize(760, 520);
    auto *root = new QVBoxLayout(this);
    auto *hint = new QLabel(
        tr("Stages are named, reader-visible revisions you choose. They survive history deletion "
           "and keep their native canvas construction."), this);
    hint->setWordWrap(true);
    root->addWidget(hint);
    auto *list = new QListWidget(this);
    root->addWidget(list, 1);
    auto *decision = new QLabel(this);
    decision->setWordWrap(true);
    decision->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(decision);
    auto *showCheck = new QCheckBox(tr("Show in reader process view"), this);
    root->addWidget(showCheck);

    auto *row = new QHBoxLayout;
    auto *capture = new QPushButton(tr("Capture current…"), this);
    auto *edit = new QPushButton(tr("Edit…"), this);
    auto *up = new QPushButton(tr("↑"), this);
    auto *down = new QPushButton(tr("↓"), this);
    auto *remove = new QPushButton(tr("Delete"), this);
    row->addWidget(capture);
    row->addWidget(edit);
    row->addWidget(up);
    row->addWidget(down);
    row->addWidget(remove);
    QPushButton *fromHistory = nullptr;
    if (openHistory) {
        fromHistory = new QPushButton(tr("Pin from history…"), this);
        row->addWidget(fromHistory);
    }
    row->addStretch(1);
    auto *close = new QPushButton(tr("Close"), this);
    row->addWidget(close);
    root->addLayout(row);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);

    auto currentId = [list]() {
        const QListWidgetItem *item = list->currentItem();
        return item ? item->data(Qt::UserRole).toString() : QString();
    };
    std::function<void()> reload;
    reload = [=, this]() {
        const QString keep = currentId();
        QSignalBlocker block(showCheck);
        list->clear();
        int keepRow = -1;
        const QVector<CanvasStage> &stages = canvas->canvas().stages;
        for (int i = 0; i < stages.size(); ++i) {
            const CanvasStage &stage = stages.at(i);
            const QString label = QStringLiteral("%1 · %2%3")
                .arg(stage.displayName(), CanvasCuration::stageRoleName(stage.role),
                     stage.showInProcess ? QString() : tr(" · hidden"));
            auto *item = new QListWidgetItem(label, list);
            item->setData(Qt::UserRole, stage.id);
            if (stage.id == keep) keepRow = i;
        }
        if (keepRow >= 0) list->setCurrentRow(keepRow);
        else if (!stages.isEmpty()) list->setCurrentRow(0);
        showCheck->setEnabled(!stages.isEmpty());
    };
    const auto refreshSelected = [=, this]() {
        const QString id = currentId();
        const CanvasStage *stage = nullptr;
        for (const CanvasStage &candidate : canvas->canvas().stages) {
            if (candidate.id == id) { stage = &candidate; break; }
        }
        QSignalBlocker block(showCheck);
        showCheck->setEnabled(stage != nullptr);
        showCheck->setChecked(stage && stage->showInProcess);
        decision->setText(stage ? stage->decision : QString());
        if (stage && stage->decision.isEmpty()) decision->setText(tr("No decision note recorded."));
    };
    connect(list, &QListWidget::currentRowChanged, this, [refreshSelected](int) { refreshSelected(); });
    connect(showCheck, &QCheckBox::toggled, this, [=, this](bool checked) {
        const QString id = currentId();
        for (const CanvasStage &stage : canvas->canvas().stages) {
            if (stage.id != id) continue;
            CanvasStage next = stage;
            next.showInProcess = checked;
            canvas->updateStage(next);
            reload();
            break;
        }
    });
    connect(capture, &QPushButton::clicked, this, [=, this]() {
        QString name, role, note;
        bool show = true;
        if (!promptStageMetadata(this, &name, &role, &note, &show)) return;
        QString error;
        if (!canvas->captureStage(name, role, note, show, {}, &error)) {
            QMessageBox::warning(this, tr("Capture stage"),
                                 error.isEmpty() ? tr("Could not capture this stage.") : error);
        }
        reload();
    });
    connect(edit, &QPushButton::clicked, this, [=, this]() {
        const QString id = currentId();
        for (const CanvasStage &stage : canvas->canvas().stages) {
            if (stage.id != id) continue;
            QString name, role, note;
            bool show = stage.showInProcess;
            if (!promptStageMetadata(this, &name, &role, &note, &show, &stage)) return;
            CanvasStage next = stage;
            next.name = name;
            next.role = role;
            next.decision = note;
            next.showInProcess = show;
            canvas->updateStage(next);
            reload();
            break;
        }
    });
    connect(up, &QPushButton::clicked, this, [=, this]() {
        if (canvas->moveStage(currentId(), -1)) reload();
    });
    connect(down, &QPushButton::clicked, this, [=, this]() {
        if (canvas->moveStage(currentId(), 1)) reload();
    });
    connect(remove, &QPushButton::clicked, this, [=, this]() {
        const QString id = currentId();
        if (id.isEmpty()) return;
        if (QMessageBox::question(this, tr("Delete stage"),
                tr("Delete this curated stage? Live canvas objects and history are untouched."))
            != QMessageBox::Yes) return;
        canvas->removeStage(id);
        reload();
    });
    if (fromHistory) {
        connect(fromHistory, &QPushButton::clicked, this, [=, this]() {
            openHistory();
            reload();
            refreshSelected();
        });
    }
    reload();
    refreshSelected();
}
