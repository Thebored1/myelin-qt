#include "canvasvalidation.h"

#include "anchor.h"
#include "canvasmigrations.h"
#include "canvasroute.h"
#include "canvasstore.h"
#include "sourceblock.h"

#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QTextDocument>
#include <QSet>

#include <algorithm>

namespace CanvasValidation {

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

EvidenceResult verifyEvidence(const CanvasWork &work, const CanvasLink &link,
                                          const AnchorLookup &anchorLookup)
{
    EvidenceResult out;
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

bool verifyAllEvidence(const CanvasWork &work, QStringList *errors,
                             const AnchorLookup &anchorLookup)
{
    bool ok = true;
    for (const CanvasLink &link : work.links) {
        const EvidenceResult evidence = verifyEvidence(work, link, anchorLookup);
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


bool verifySourceObjects(const QVector<CanvasObject> &objects, QStringList *errors)
{
    CanvasWork temporary;
    temporary.objects = objects;
    for (const CanvasObject &object : objects) {
        if (object.kind == QLatin1String("source") && !object.sourcePath.isEmpty()
            && !temporary.sourceHashes.contains(object.sourcePath)) {
            temporary.sourceHashes.insert(object.sourcePath, object.sourceSha256);
        }
    }
    return verifyWorkSources(temporary, errors);
}

bool verifyCuratedSnapshot(const QByteArray &raw, const QString &kind,
                           const AnchorLookup &anchorLookup, QStringList *errors)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errors) errors->append(QStringLiteral("curated snapshot is not valid JSON"));
        return false;
    }
    if (kind == QLatin1String("stage")) {
        QJsonObject migrated = doc.object();
        QString schemaError;
        if (!CanvasMigrations::migrateAndValidate(migrated, &schemaError)) {
            if (errors) errors->append(schemaError);
            return false;
        }
        const CanvasWork work = CanvasWork::fromJson(migrated);
        if (work.id.isEmpty() && work.objects.isEmpty() && work.views.isEmpty()) {
            if (errors) errors->append(QStringLiteral("stage snapshot is empty or invalid"));
            return false;
        }
        return verifyWorkSources(work, errors) && verifyAllEvidence(work, errors, anchorLookup);
    }
    if (kind == QLatin1String("alternative")) {
        const QJsonObject root = doc.object();
        if (root.value(QStringLiteral("kind")).toString() != QLatin1String("alternative")) {
            if (errors) errors->append(QStringLiteral("curated snapshot is not an alternative"));
            return false;
        }
        QVector<CanvasObject> objects;
        QSet<QString> ids;
        for (const QJsonValue &value : root.value(QStringLiteral("objects")).toArray()) {
            CanvasObject object = CanvasObject::fromJson(value.toObject());
            if (object.id.isEmpty() || ids.contains(object.id)) continue;
            ids.insert(object.id);
            objects.append(object);
        }
        if (objects.isEmpty()) {
            if (errors) errors->append(QStringLiteral("alternative snapshot contains no objects"));
            return false;
        }
        CanvasWork temp;
        temp.objects = objects;
        for (const QJsonValue &value : root.value(QStringLiteral("links")).toArray()) {
            CanvasLink link = CanvasLink::fromJson(value.toObject());
            if (ids.contains(link.fromId) && ids.contains(link.toId)) temp.links.append(link);
        }
        return verifySourceObjects(objects, errors)
            && verifyAllEvidence(temp, errors, anchorLookup);
    }
    if (errors) errors->append(QStringLiteral("unknown curated snapshot kind"));
    return false;
}


PublicationResult checkPublication(const CanvasWork &work, const AnchorLookup &anchorLookup,
                                   const QVector<CuratedSnapshotInput> &curated,
                                   const QStringList &publishedAssets)
{
    PublicationResult result;
    QJsonObject serialized = work.toJson();
    QString schemaError;
    if (!CanvasMigrations::migrateAndValidate(serialized, &schemaError)) {
        result.structuralErrors.append(schemaError);
    }
    verifyWorkSources(work, &result.sourceErrors);
    verifyAllEvidence(work, &result.evidenceErrors, anchorLookup);
    for (int i = 0; i < work.views.size(); ++i) {
        const CanvasRoute::Status status = CanvasRoute::evaluate(work, work.views.at(i));
        if (status.frameBroken) {
            result.routeErrors.append(QStringLiteral("view %1 is stale (broken frame): %2")
                                          .arg(i + 1).arg(status.reason));
        } else if (status.sceneChanged) {
            result.routeErrors.append(QStringLiteral("view %1 is stale — requires acknowledgement "
                                                     "of scene changes: %2")
                                          .arg(i + 1).arg(status.reason));
        }
    }
    QSet<QString> assetPages; // path|page
    auto collectAssets = [&assetPages](const QVector<CanvasObject> &objects) {
        for (const CanvasObject &object : objects) {
            if (object.kind == QLatin1String("source") && !object.sourcePath.isEmpty()) {
                assetPages.insert(object.sourcePath + QChar(0x1f) + QString::number(object.page));
            }
        }
    };
    collectAssets(work.objects);

    for (const CuratedSnapshotInput &input : curated) {
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(input.raw, &parseError);
        const QString label = input.label.isEmpty() ? input.kind : input.label;
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            result.structuralErrors.append(QStringLiteral("curated %1 has invalid JSON: %2")
                                               .arg(label, parseError.errorString()));
            continue;
        }
        const QJsonObject root = doc.object();
        if (input.kind == QLatin1String("stage")) {
            QJsonObject migrated = root;
            QString error;
            if (!CanvasMigrations::migrateAndValidate(migrated, &error)) {
                result.structuralErrors.append(QStringLiteral("stage %1: %2").arg(label, error));
                continue;
            }
            const CanvasWork stage = CanvasWork::fromJson(migrated);
            verifyWorkSources(stage, &result.sourceErrors);
            verifyAllEvidence(stage, &result.evidenceErrors, anchorLookup);
            collectAssets(stage.objects);
        } else if (input.kind == QLatin1String("alternative")) {
            if (root.value(QStringLiteral("kind")).toString() != QLatin1String("alternative")) {
                result.structuralErrors.append(QStringLiteral("alternative %1 has wrong kind").arg(label));
                continue;
            }
            QVector<CanvasObject> objects;
            QSet<QString> ids;
            for (const QJsonValue &value : root.value(QStringLiteral("objects")).toArray()) {
                const CanvasObject object = CanvasObject::fromJson(value.toObject());
                if (object.id.isEmpty() || ids.contains(object.id)) continue;
                ids.insert(object.id);
                objects.append(object);
            }
            if (objects.isEmpty()) {
                result.structuralErrors.append(QStringLiteral("alternative %1 has no objects").arg(label));
                continue;
            }
            verifySourceObjects(objects, &result.sourceErrors);
            CanvasWork temp;
            temp.objects = objects;
            for (const QJsonValue &value : root.value(QStringLiteral("links")).toArray()) {
                CanvasLink link = CanvasLink::fromJson(value.toObject());
                if (ids.contains(link.fromId) && ids.contains(link.toId)) temp.links.append(link);
            }
            verifyAllEvidence(temp, &result.evidenceErrors, anchorLookup);
            collectAssets(objects);
        } else {
            result.structuralErrors.append(QStringLiteral("unknown curated kind %1").arg(input.kind));
        }
    }

    // Asset completeness: every referenced Source exists and any required PDF
    // page is present; explicitly published asset files must exist and be non-empty.
    QHash<QString, QSet<int>> pagesByPath;
    QHash<QString, int> pageCounts;
    for (const QString &key : std::as_const(assetPages)) {
        const int sep = key.lastIndexOf(QChar(0x1f));
        const QString path = key.left(sep);
        const int page = key.mid(sep + 1).toInt();
        pagesByPath[path].insert(page);
    }
    QSet<QString> checkedPdf;
    for (auto it = pagesByPath.cbegin(); it != pagesByPath.cend(); ++it) {
        const QString path = it.key();
        const QFileInfo info(path);
        if (!info.isFile()) {
            result.assetErrors.append(QStringLiteral("missing Source asset: %1").arg(info.fileName()));
            continue;
        }
        if (info.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0) {
            if (checkedPdf.contains(path)) continue;
            checkedPdf.insert(path);
            QPdfDocument pdf;
            if (pdf.load(path) != QPdfDocument::Error::None || pdf.pageCount() <= 0) {
                result.assetErrors.append(QStringLiteral("Source PDF is unreadable: %1")
                                              .arg(info.fileName()));
                continue;
            }
            for (int page : it.value()) {
                if (page < 0 || page >= pdf.pageCount()) {
                    result.assetErrors.append(QStringLiteral("Source %1 lacks page %2")
                                                  .arg(info.fileName()).arg(page + 1));
                }
            }
        } else if (info.suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) == 0
                   || info.suffix().compare(QStringLiteral("jpg"), Qt::CaseInsensitive) == 0
                   || info.suffix().compare(QStringLiteral("jpeg"), Qt::CaseInsensitive) == 0
                   || info.suffix().compare(QStringLiteral("webp"), Qt::CaseInsensitive) == 0
                   || info.suffix().compare(QStringLiteral("bmp"), Qt::CaseInsensitive) == 0
                   || info.suffix().compare(QStringLiteral("gif"), Qt::CaseInsensitive) == 0) {
            QImageReader reader(path);
            if (!reader.canRead()) {
                result.assetErrors.append(QStringLiteral("Source image is unreadable: %1")
                                              .arg(info.fileName()));
            }
        }
    }
    for (const QString &asset : publishedAssets) {
        const QFileInfo info(asset);
        if (!info.isFile() || info.size() <= 0) {
            result.assetErrors.append(QStringLiteral("published asset is missing/empty: %1")
                                          .arg(info.fileName()));
        }
    }
    return result;
}

} // namespace CanvasValidation
