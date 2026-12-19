#include "exporter.h"

#include <QResource>

#include "canvascuration.h"
#include "canvasvalidation.h"
#include "canvasroute.h"
#include "canvasmigrations.h"
#include "canvasstore.h"
#include "canvasvisuals.h"
#include "markdownrenderer.h"
#include "note.h"
#include "sourceblock.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QSaveFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <memory>

static void ensurePublishResources()
{
    Q_INIT_RESOURCE(publish);
}

namespace {
QByteArray resource(const QString &name)
{
    ensurePublishResources();
    QFile file(QStringLiteral(":/publish/") + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonArray rectJson(const QRectF &r)
{
    const auto round2 = [](qreal v) { return std::round(v * 100.0) / 100.0; };
    return {round2(r.x()), round2(r.y()), round2(r.width()), round2(r.height())};
}

// One loaded copy per source, opened once per export.
struct ExportSource
{
    std::unique_ptr<QPdfDocument> pdf;
    QString text;      // non-PDF sources: the text the app anchors into
    bool pdfOk = false;
    bool textOk = false;
};

// The quote highlighted on its page: the block (context) plus a margin,
// rendered at 2x. Only for bundled files, so nothing is republished that
// the source itself is not.
bool writeCrop(QPdfDocument &pdf, int page, const QRectF &context,
               const QVector<QRectF> &quoteRects, const QString &path)
{
    const QSizeF pageSize = pdf.pagePointSize(page);
    const qreal scale = 2.0;
    QRectF area = context;
    for (const QRectF &r : quoteRects) area = area.united(r);
    area = area.adjusted(-10, -8, 10, 8).intersected(QRectF(QPointF(0, 0), pageSize));
    if (area.isEmpty()) return false;
    const QImage pageImage = pdf.render(page, (pageSize * scale).toSize());
    if (pageImage.isNull()) return false;
    QImage crop(QRectF(area.topLeft() * scale, area.size() * scale).toAlignedRect().size(),
                QImage::Format_RGB32);
    crop.fill(Qt::white);
    QPainter painter(&crop);
    painter.drawImage(QPointF(0, 0), pageImage,
                      QRectF(area.topLeft() * scale, area.size() * scale));
    painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    for (const QRectF &r : quoteRects) {
        painter.fillRect(QRectF((r.topLeft() - area.topLeft()) * scale, r.size() * scale),
                         QColor(255, 214, 64));
    }
    painter.end();
    return crop.save(path, "PNG");
}

// QtPdf returns one box per glyph. Readers want one per line: join boxes
// that share a line (vertical overlap) and sit close together, at the
// line's full height.
QVector<QRectF> mergeLineRects(QVector<QRectF> rects)
{
    std::sort(rects.begin(), rects.end(), [](const QRectF &a, const QRectF &b) {
        return a.center().y() < b.center().y()
            || (a.center().y() == b.center().y() && a.left() < b.left());
    });
    QVector<QRectF> lines;
    for (const QRectF &r : std::as_const(rects)) {
        bool joined = false;
        for (QRectF &line : lines) {
            const qreal overlap = std::min(line.bottom(), r.bottom()) - std::max(line.top(), r.top());
            const qreal height = std::max(line.height(), r.height());
            const qreal gap = std::max(line.left(), r.left()) - std::min(line.right(), r.right());
            if (overlap > 0.4 * std::min(line.height(), r.height()) && gap < 2.0 * height) {
                line = line.united(r);
                joined = true;
                break;
            }
        }
        if (!joined) lines.append(r);
    }
    for (QRectF &line : lines) line.adjust(-0.5, -1.0, 0.5, 1.0);
    return lines;
}

QString jsonForScript(const QJsonDocument &doc)
{
    // Safe inside <script type="application/json">.
    return QString::fromUtf8(doc.toJson(QJsonDocument::Compact))
        .replace(QStringLiteral("</"), QStringLiteral("<\\/"));
}
} // namespace

bool exportNote(const Note &note, const QString &directory, const QString &blockStorePath,
                QString *error)
{
    QDir dir(directory);

    // Sources: bundle what may be redistributed, link the rest.
    QHash<QString, QString> bundled; // app path -> relative path in export
    QJsonArray sources;
    for (const QString &path : note.documents) {
        const SourceInfo info = note.sourceInfo.value(path);
        QJsonObject source = info.toJson();
        source.insert(QStringLiteral("name"), QFileInfo(path).fileName());
        source.insert(QStringLiteral("url"), info.url());
        if (info.bundleAllowed()) {
            dir.mkpath(QStringLiteral("sources"));
            const QString relative = QStringLiteral("sources/") + QFileInfo(path).fileName();
            QFile::remove(dir.filePath(relative));
            if (!QFile::copy(path, dir.filePath(relative))) {
                if (error) *error = QStringLiteral("Could not copy %1").arg(path);
                return false;
            }
            QFile::setPermissions(dir.filePath(relative),
                                  QFile::permissions(dir.filePath(relative)) | QFileDevice::WriteOwner);
            bundled.insert(path, relative);
            source.insert(QStringLiteral("bundled"), relative);
        } else {
            source.insert(QStringLiteral("bundled"), QJsonValue::Null);
        }
        sources.append(source);
    }

    // Attribution, printed as plain HTML (visible without JavaScript). CC BY
    // and BY-SA require title, creators, source link and licence link next
    // to any republished copy.
    QString attribution = QStringLiteral("<section class=\"sources\"><h2>Sources</h2><ol>");
    for (const QString &path : note.documents) {
        const SourceInfo info = note.sourceInfo.value(path);
        const QString name = QFileInfo(path).fileName();
        QString item = QStringLiteral("<li>");
        const QString title = info.title.isEmpty() ? name : info.title;
        item += QStringLiteral("“%1”").arg(title.toHtmlEscaped());
        if (!info.authors.isEmpty()) {
            item += QStringLiteral(" by ") + info.authors.join(QStringLiteral(", ")).toHtmlEscaped();
        }
        item += QStringLiteral(".");
        if (!info.url().isEmpty()) {
            item += QStringLiteral(" <a href=\"%1\">%1</a>.").arg(info.url().toHtmlEscaped());
        }
        if (!info.isPaper()) {
            item += QStringLiteral(" The author's own file, included as <a href=\"%1\">%1</a>.")
                        .arg(bundled.value(path).toHtmlEscaped());
        } else if (info.bundleAllowed()) {
            const QString url = SourceInfo::licenceUrl(info.licence);
            const QString licence = SourceInfo::licenceName(info.licence).toHtmlEscaped();
            item += QStringLiteral(" Licence: %1.")
                        .arg(url.isEmpty() ? licence
                                           : QStringLiteral("<a href=\"%1\">%2</a>").arg(url, licence));
            if (url.endsWith(QLatin1String("/licenses/"))) {
                item += QStringLiteral(" See the source for the licence version.");
            }
            const QString version = SourceInfo::versionName(info.copyVersion);
            if (!version.isEmpty() && info.copyVersion != QLatin1String("publishedVersion")) {
                item += QStringLiteral(" <strong>The included file is the %1, not the published "
                                       "article;</strong> quotes are anchored to this version.")
                            .arg(version.toHtmlEscaped());
            }
            item += QStringLiteral(" Included unmodified, as a separate file: <a href=\"%1\">%1</a>.")
                        .arg(bundled.value(path).toHtmlEscaped());
            if (!info.downloadedFrom.isEmpty()) {
                item += QStringLiteral(" Retrieved from %1.").arg(QUrl(info.downloadedFrom).host().toHtmlEscaped());
            }
        } else {
            item += QStringLiteral(" Not included here; follow the link to read it.");
        }
        attribution += item + QStringLiteral("</li>");
    }
    attribution += QStringLiteral("</ol></section>");

    // Anchors: identical struct, plus how to reach the source, plus the
    // geometry the reader needs to show the quote - only once the quote has
    // been found at its offsets. Export is a one-off, so QtPdf's own text
    // and selection (the offset authority) are used directly here.
    SourceBlockStore blockStore(blockStorePath);
    const bool haveBlocks = !blockStorePath.isEmpty() && QFileInfo::exists(blockStorePath)
        && blockStore.open();
    QHash<QString, std::shared_ptr<ExportSource>> loaded;
    auto sourceFor = [&loaded](const QString &path) -> ExportSource & {
        auto it = loaded.find(path);
        if (it != loaded.end()) return *it.value();
        auto shared = std::make_shared<ExportSource>();
        ExportSource &source = *shared;
        if (QFileInfo(path).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0) {
            source.pdf = std::make_unique<QPdfDocument>();
            source.pdfOk = source.pdf->load(path) == QPdfDocument::Error::None;
        } else {
            bool plain = true;
            source.text = SourceBlockExtractor::sourceContent(path, &plain);
            source.textOk = !source.text.isNull() && plain;
        }
        loaded.insert(path, shared);
        return source;
    };
    QHash<QString, QByteArray> shas;
    QJsonArray anchors;
    const QVector<bool> referenced = Note::referencedAnchors(note.body, note.anchors);
    for (qsizetype i = 0; i < note.anchors.size(); ++i) {
        if (!referenced.at(i)) {
            anchors.append(QJsonValue::Null); // removed from the note: not published
            continue;
        }
        Anchor anchor = note.anchors.at(i);
        const QString localPath = anchor.sourceUri;
        const SourceInfo info = note.sourceInfo.value(anchor.sourceUri);
        anchor.sourceKind = info.kind;
        anchor.sourceId = info.id;
        // Locator: the bundled copy if there is one, otherwise nothing local.
        anchor.sourceUri = bundled.value(anchor.sourceUri);
        QJsonObject json = anchor.toJson();

        // 1. Is the quote at its offsets in the author's copy?
        bool verified = false;
        ExportSource *source = nullptr;
        if (!localPath.isEmpty() && QFileInfo::exists(localPath) && !anchor.text.isEmpty()) {
            if (!shas.contains(localPath)) shas.insert(localPath, AnchorResolver::cachedFileSha256(localPath));
            if (shas.value(localPath) == anchor.sourceSha256) {
                source = &sourceFor(localPath);
                if (source->pdfOk && anchor.page < source->pdf->pageCount()) {
                    verified = source->pdf->getAllText(anchor.page).text()
                                   .mid(anchor.start, anchor.end - anchor.start) == anchor.text;
                } else if (source->textOk) {
                    verified = QStringView(source->text).mid(anchor.start, anchor.end - anchor.start)
                               == anchor.text;
                }
            }
        }
        json.insert(QStringLiteral("verified_at_export"), verified);

        // 2. Its block row, only if the block holds exactly the quote at
        // the same page offsets. Text is not exported: readers slice it.
        QRectF blockBox;
        if (verified && haveBlocks) {
            SourceBlock block;
            bool found = !anchor.blockId.isEmpty() && blockStore.blockById(anchor.blockId, &block)
                && block.page == anchor.page
                && block.textStart + int(anchor.blockStart) == int(anchor.start)
                && block.textStart + int(anchor.blockEnd) == int(anchor.end);
            if (!found) {
                // Pinned before blocks existed (or on a retired block): the
                // active block that holds the verified span, if one does.
                const QVector<SourceBlock> onPage = blockStore.blocksForPage(
                    anchor.sourceSha256, QStringLiteral("text"), anchor.page);
                for (const SourceBlock &candidate : onPage) {
                    if (candidate.textStart <= int(anchor.start) && int(anchor.end) <= candidate.textEnd) {
                        block = candidate;
                        found = true;
                        json.insert(QStringLiteral("block_id"), QString::fromLatin1(block.id.toHex()));
                        json.insert(QStringLiteral("block_start"), qint64(anchor.start) - block.textStart);
                        json.insert(QStringLiteral("block_end"), qint64(anchor.end) - block.textStart);
                        anchor.blockStart = quint32(int(anchor.start) - block.textStart);
                        anchor.blockEnd = quint32(int(anchor.end) - block.textStart);
                        break;
                    }
                }
            }
            if (found
                && QStringView(block.text).mid(anchor.blockStart, anchor.blockEnd - anchor.blockStart)
                       == anchor.text) {
                QJsonObject row;
                row.insert(QStringLiteral("page"), block.page);
                row.insert(QStringLiteral("text_start"), block.textStart);
                row.insert(QStringLiteral("text_end"), block.textEnd);
                row.insert(QStringLiteral("kind"), block.kind);
                row.insert(QStringLiteral("recipe"), block.recipe);
                row.insert(QStringLiteral("recipe_version"), qint64(block.recipeVersion));
                if (source && source->pdfOk) {
                    row.insert(QStringLiteral("box"), rectJson(block.box));
                    blockBox = block.box;
                }
                json.insert(QStringLiteral("block"), row);
            }
        }

        // 3. Where the quote's characters are on the page (PDF points, top-
        // left origin), and a highlighted crop for bundled copies.
        if (verified && source && source->pdfOk) {
            const QPdfSelection selection = source->pdf->getSelectionAtIndex(
                anchor.page, int(anchor.start), int(anchor.end - anchor.start));
            QVector<QRectF> glyphs;
            for (const QPolygonF &polygon : selection.bounds()) {
                const QRectF r = polygon.boundingRect();
                if (!r.isEmpty()) glyphs.append(r);
            }
            const QVector<QRectF> rects = mergeLineRects(glyphs);
            QJsonArray rectArray;
            for (const QRectF &r : rects) rectArray.append(rectJson(r));
            if (!rects.isEmpty()) {
                const QSizeF size = source->pdf->pagePointSize(anchor.page);
                json.insert(QStringLiteral("page_size"), QJsonArray{size.width(), size.height()});
                json.insert(QStringLiteral("quote_rects"), rectArray);
                if (bundled.contains(localPath)) {
                    dir.mkpath(QStringLiteral("quotes"));
                    const QString relative = QStringLiteral("quotes/%1.png").arg(i + 1);
                    QRectF context = blockBox;
                    if (context.isEmpty()) {
                        for (const QRectF &r : std::as_const(rects)) context = context.united(r);
                    }
                    if (writeCrop(*source->pdf, anchor.page, context, rects, dir.filePath(relative))) {
                        json.insert(QStringLiteral("crop"), relative);
                    }
                }
            }
        }
        anchors.append(json);
    }
    const QJsonDocument anchorsDoc(anchors);

    QString body = MarkdownRenderer::toExportHtml(note.body);
    static const QRegularExpression link(QStringLiteral("<a href=\"anchor:([a-z][a-z0-9]*)\">(.*?)</a>"));
    QString out;
    qsizetype last = 0;
    for (auto it = link.globalMatch(body); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += QStringView(body).mid(last, m.capturedStart() - last);
        // The link names the quote by ID; the viewer opens its first piece.
        const QVector<int> pieces = Note::anchorIndices(note.anchors, m.captured(1));
        out += QStringLiteral("<span class=\"anchor\" tabindex=\"0\" data-index=\"%1\" data-id=\"%2\">%3</span>")
                   .arg(pieces.isEmpty() ? -1 : pieces.first()).arg(m.captured(1), m.captured(2));
        last = m.capturedEnd();
    }
    out += QStringView(body).mid(last);

    QString html = QString::fromUtf8(resource(QStringLiteral("reader.html")));
    html.replace(QStringLiteral("{{TITLE}}"), note.displayTitle().toHtmlEscaped());
    html.replace(QStringLiteral("{{BODY}}"), out);
    html.replace(QStringLiteral("{{ATTRIBUTION}}"), attribution);
    html.replace(QStringLiteral("{{ANCHORS}}"), jsonForScript(anchorsDoc));
    html.replace(QStringLiteral("{{SOURCES}}"), jsonForScript(QJsonDocument(sources)));
    html.replace(QStringLiteral("{{SCRIPT}}"), QString::fromUtf8(resource(QStringLiteral("reader.js"))));

    const QList<QPair<QString, QByteArray>> files = {
        {QStringLiteral("note.html"), html.toUtf8()},
        {QStringLiteral("anchors.json"), anchorsDoc.toJson(QJsonDocument::Indented)},
        {QStringLiteral("verify.py"), resource(QStringLiteral("verify.py"))},
    };
    for (const auto &[name, data] : files) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(data) != data.size()) {
            if (error) *error = QStringLiteral("Could not write %1").arg(name);
            return false;
        }
    }
    return true;
}


namespace {

QByteArray readCuratedFile(const QString &dirPath, const QString &hash, QString *error)
{
    if (hash.size() != 64) {
        if (error) *error = QStringLiteral("Invalid curated snapshot reference.");
        return {};
    }
    for (QChar c : hash) {
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9'))
              || (c >= QLatin1Char('a') && c <= QLatin1Char('f')))) {
            if (error) *error = QStringLiteral("Invalid curated snapshot reference.");
            return {};
        }
    }
    QFile file(QDir(dirPath).filePath(hash + QStringLiteral(".json.gz")));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("A curated snapshot is missing.");
        return {};
    }
    const QByteArray raw = qUncompress(file.readAll());
    if (raw.isEmpty()) {
        if (error) *error = QStringLiteral("A curated snapshot is corrupt.");
        return {};
    }
    const QString actual = QString::fromLatin1(
        QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
    if (actual != hash) {
        if (error) *error = QStringLiteral("A curated snapshot failed its SHA-256 check.");
        return {};
    }
    return raw;
}

void rewriteWorkSources(CanvasWork &work, const QHash<QString, QString> &pathToRel)
{
    QVector<QString> sources;
    QHash<QString, QByteArray> hashes;
    for (CanvasObject &object : work.objects) {
        if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
        const QString original = object.sourcePath;
        const auto it = pathToRel.constFind(original);
        object.sourcePath = it != pathToRel.cend()
            ? it.value()
            : QStringLiteral("sources/") + QFileInfo(original).fileName();
        if (!sources.contains(object.sourcePath)) sources.append(object.sourcePath);
        const QByteArray sha = object.sourceSha256.size() == 32
            ? object.sourceSha256 : work.sourceHashes.value(original);
        if (sha.size() == 32) hashes.insert(object.sourcePath, sha);
    }
    work.sources = sources;
    work.sourceHashes = hashes;
}

void rewritePayloadSources(CanvasCuration::AlternativePayload &payload,
                           const QHash<QString, QString> &pathToRel)
{
    for (CanvasObject &object : payload.objects) {
        if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
        const auto it = pathToRel.constFind(object.sourcePath);
        if (it != pathToRel.cend()) object.sourcePath = it.value();
        else object.sourcePath = QStringLiteral("sources/") + QFileInfo(object.sourcePath).fileName();
    }
}

QString uniqueExportName(const QString &wanted, QSet<QString> &used)
{
    const QFileInfo info(wanted);
    const QString base = info.completeBaseName().isEmpty() ? QStringLiteral("source")
                                                           : info.completeBaseName();
    const QString suffix = info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix();
    QString name = base + suffix;
    for (int n = 2; used.contains(name); ++n) name = QStringLiteral("%1-%2%3").arg(base).arg(n).arg(suffix);
    used.insert(name);
    return name;
}

QJsonObject objectExportJson(const CanvasObject &object)
{
    QJsonObject json = object.toJson();
    if (object.kind == QLatin1String("visual")) {
        json.insert(QStringLiteral("visual_display"), CanvasVisuals::display(object));
    }
    return json;
}

QJsonObject linkExportJson(const CanvasWork &work, const CanvasLink &link,
                           const CanvasCuration::AnchorLookup &anchorLookup)
{
    QJsonObject json = link.toJson();
    const CanvasCuration::EvidenceVerification evidence =
        CanvasValidation::verifyEvidence(work, link, anchorLookup);
    json.insert(QStringLiteral("evidence_verified"), evidence.verified);
    json.insert(QStringLiteral("evidence_status"),
                evidence.ok ? (evidence.verified ? QStringLiteral("verified")
                                                 : QStringLiteral("association"))
                            : QStringLiteral("invalid"));
    if (!evidence.quote.isEmpty()) json.insert(QStringLiteral("evidence_quote"), evidence.quote);
    if (evidence.page >= 0) json.insert(QStringLiteral("evidence_page"), evidence.page);
    if (!evidence.region.isEmpty()) json.insert(QStringLiteral("evidence_region"), rectJson(evidence.region));
    if (evidence.verified) {
        QJsonObject resolved{
            {QStringLiteral("kind"), evidence.kind},
            {QStringLiteral("page"), evidence.page},
            {QStringLiteral("text"), evidence.quote},
            {QStringLiteral("source_id"), evidence.sourceId},
            {QStringLiteral("revision"), evidence.revision},
        };
        if (!evidence.noteId.isEmpty()) resolved.insert(QStringLiteral("note_id"), evidence.noteId);
        if (!evidence.anchorId.isEmpty()) resolved.insert(QStringLiteral("anchor_id"), evidence.anchorId);
        if (evidence.start >= 0 && evidence.end >= evidence.start) {
            resolved.insert(QStringLiteral("start"), evidence.start);
            resolved.insert(QStringLiteral("end"), evidence.end);
        }
        if (evidence.blockId.size() == 32) {
            resolved.insert(QStringLiteral("block_id"), QString::fromLatin1(evidence.blockId.toHex()));
            resolved.insert(QStringLiteral("block_start"), evidence.blockStart);
            resolved.insert(QStringLiteral("block_end"), evidence.blockEnd);
        }
        if (!evidence.region.isEmpty()) resolved.insert(QStringLiteral("region"), rectJson(evidence.region));
        if (!evidence.highlightRect.isEmpty()) {
            resolved.insert(QStringLiteral("rect"), rectJson(evidence.highlightRect));
        }
        json.insert(QStringLiteral("evidence_resolved"), resolved);
    }
    return json;
}

QJsonArray exportLinks(const CanvasWork &work,
                       const CanvasCuration::AnchorLookup &anchorLookup)
{
    QJsonArray links;
    for (const CanvasLink &link : work.links) links.append(linkExportJson(work, link, anchorLookup));
    return links;
}

QJsonObject workExportJson(const CanvasWork &work, const QJsonArray &links)
{
    QJsonObject json = work.toJson();
    QJsonArray objects;
    for (const CanvasObject &object : work.objects) objects.append(objectExportJson(object));
    json.insert(QStringLiteral("objects"), objects);
    json.insert(QStringLiteral("links"), links);
    return json;
}

} // namespace

bool exportCanvas(const CanvasWork &canvas, const QString &canvasDirectory,
                  const QString &curatedDirectory, const QString &directory,
                  QString *error,
                  std::function<bool(const QString &, const QString &, Anchor *)> anchorLookup)
{
    Q_UNUSED(canvasDirectory);
    const CanvasCuration::AnchorLookup lookup = anchorLookup;
    {
        QJsonObject serialized = canvas.toJson();
        QString schemaError;
        if (!CanvasMigrations::migrateAndValidate(serialized, &schemaError)) {
            if (error) *error = QStringLiteral("Canvas export blocked: %1").arg(schemaError);
            return false;
        }
    }
    QDir dir(directory);
    if (!dir.mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Could not create the export folder.");
        return false;
    }

    struct StageExport
    {
        CanvasStage meta;
        CanvasWork work;
        QJsonArray links;
    };
    struct AltExport
    {
        CanvasAlternative meta;
        CanvasCuration::AlternativePayload payload;
        QJsonArray links;
    };
    QVector<StageExport> stages;
    QVector<AltExport> alternatives;
    QSet<QString> sourcePaths;
    QHash<QString, QSet<int>> usedPages;

    auto collectWork = [&](const CanvasWork &work) {
        for (const CanvasObject &object : work.objects) {
            if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
            sourcePaths.insert(object.sourcePath);
            usedPages[object.sourcePath].insert(object.page);
        }
        for (const CanvasLink &link : work.links) {
            if (link.evidenceKind == QLatin1String("association")
                || link.evidencePage < 0) continue;
            for (const CanvasObject &object : work.objects) {
                if (object.id != link.toId || object.kind != QLatin1String("source")
                    || object.sourcePath.isEmpty()) continue;
                sourcePaths.insert(object.sourcePath);
                usedPages[object.sourcePath].insert(link.evidencePage);
                break;
            }
        }
    };
    collectWork(canvas);

    for (const CanvasStage &meta : canvas.stages) {
        if (!meta.showInProcess) continue;
        QString readError;
        const QByteArray raw = readCuratedFile(curatedDirectory, meta.snapshot, &readError);
        if (raw.isEmpty()) {
            if (error) *error = QStringLiteral("Stage “%1”: %2").arg(meta.displayName(), readError);
            return false;
        }
        QStringList curatedErrors;
        if (!CanvasValidation::verifyCuratedSnapshot(raw, QStringLiteral("stage"), lookup,
                                                     &curatedErrors)) {
            if (error) *error = QStringLiteral("Stage “%1” export blocked: %2")
                                    .arg(meta.displayName(), curatedErrors.join(QStringLiteral("; ")));
            return false;
        }
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            if (error) *error = QStringLiteral("Stage “%1” has a corrupt snapshot.").arg(meta.displayName());
            return false;
        }
        CanvasWork work = CanvasWork::fromJson(doc.object());
        work.stages.clear();
        work.alternatives.clear();
        collectWork(work);
        stages.append({meta, work, exportLinks(work, lookup)});
    }
    for (const CanvasAlternative &meta : canvas.alternatives) {
        if (!meta.showInProcess) continue;
        QString readError;
        const QByteArray raw = readCuratedFile(curatedDirectory, meta.snapshot, &readError);
        if (raw.isEmpty()) {
            if (error) *error = QStringLiteral("Alternative “%1”: %2")
                                    .arg(meta.displayName(), readError);
            return false;
        }
        QStringList curatedErrors;
        if (!CanvasValidation::verifyCuratedSnapshot(raw, QStringLiteral("alternative"), lookup,
                                                     &curatedErrors)) {
            if (error) *error = QStringLiteral("Alternative “%1” export blocked: %2")
                                    .arg(meta.displayName(), curatedErrors.join(QStringLiteral("; ")));
            return false;
        }
        AltExport item;
        if (!CanvasCuration::parseAlternativeSnapshot(raw, &item.payload, &readError)) {
            if (error) *error = QStringLiteral("Alternative “%1”: %2")
                                    .arg(meta.displayName(), readError);
            return false;
        }
        item.meta = meta;
        {
            CanvasWork linkWork;
            linkWork.objects = item.payload.objects;
            linkWork.links = item.payload.links;
            item.links = exportLinks(linkWork, lookup);
        }
        for (const CanvasObject &object : item.payload.objects) {
            if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
            sourcePaths.insert(object.sourcePath);
            usedPages[object.sourcePath].insert(object.page);
        }
        alternatives.append(item);
    }

    // Verify the current Work and every curated stage/alternative against its
    // recorded immutable source SHA-256 before writing anything. Missing or
    // replaced evidence blocks export loudly instead of degrading to a
    // placeholder in the reader.
    {
        for (int i = 0; i < canvas.views.size(); ++i) {
            const CanvasView &view = canvas.views.at(i);
            const CanvasRoute::Status route = CanvasRoute::evaluate(canvas, view);
            if (route.frameBroken) {
                if (error) *error = QStringLiteral("Canvas export blocked: route view %1 is stale "
                                                   "(broken frame: %2). Reframe or remove the view before publishing.")
                                        .arg(i + 1)
                                        .arg(route.reason);
                return false;
            }
            if (route.sceneChanged) {
                if (error) *error = QStringLiteral("Canvas export blocked: route view %1 requires author "
                                                   "acknowledgement of scene changes (%2). Acknowledge "
                                                   "the content change or reframe before publishing.")
                                        .arg(i + 1)
                                        .arg(route.reason);
                return false;
            }
        }
        QStringList problems;
        if (!CanvasValidation::verifyWorkSources(canvas, &problems)) {
            if (error) *error = QStringLiteral("Canvas export blocked: %1")
                                    .arg(problems.join(QStringLiteral("; ")));
            return false;
        }
        problems.clear();
        if (!CanvasValidation::verifyAllEvidence(canvas, &problems, lookup)) {
            if (error) *error = QStringLiteral("Canvas export blocked: %1")
                                    .arg(problems.join(QStringLiteral("; ")));
            return false;
        }
        for (const StageExport &item : stages) {
            problems.clear();
            if (!CanvasValidation::verifyWorkSources(item.work, &problems)) {
                if (error) *error = QStringLiteral("Stage “%1” export blocked: %2")
                                        .arg(item.meta.displayName(),
                                             problems.join(QStringLiteral("; ")));
                return false;
            }
            problems.clear();
            if (!CanvasValidation::verifyAllEvidence(item.work, &problems, lookup)) {
                if (error) *error = QStringLiteral("Stage “%1” export blocked: %2")
                                        .arg(item.meta.displayName(),
                                             problems.join(QStringLiteral("; ")));
                return false;
            }
        }
        for (const AltExport &item : alternatives) {
            problems.clear();
            if (!CanvasCuration::verifyPayloadSources(item.payload, &problems)) {
                if (error) *error = QStringLiteral("Alternative “%1” export blocked: %2")
                                        .arg(item.meta.displayName(),
                                             problems.join(QStringLiteral("; ")));
                return false;
            }
            CanvasWork altWork;
            altWork.objects = item.payload.objects;
            altWork.links = item.payload.links;
            problems.clear();
            if (!CanvasValidation::verifyAllEvidence(altWork, &problems, lookup)) {
                if (error) *error = QStringLiteral("Alternative “%1” export blocked: %2")
                                        .arg(item.meta.displayName(),
                                             problems.join(QStringLiteral("; ")));
                return false;
            }
        }
    }

    QStringList sortedSources(sourcePaths.begin(), sourcePaths.end());
    std::sort(sortedSources.begin(), sortedSources.end());
    QHash<QString, QString> pathToRel;
    QJsonObject sourceMap;
    QSet<QString> usedSourceNames;
    QSet<QString> usedPageNames;
    dir.mkpath(QStringLiteral("sources"));
    for (const QString &path : std::as_const(sortedSources)) {
        const QFileInfo info(path);
        if (!info.isFile()) {
            if (error) *error = QStringLiteral("Source file is missing: %1").arg(info.fileName());
            return false;
        }
        const QString unique = uniqueExportName(info.fileName(), usedSourceNames);
        const QString relative = QStringLiteral("sources/") + unique;
        const QString target = dir.filePath(relative);
        QFile::remove(target);
        if (!QFile::copy(path, target)) {
            if (error) *error = QStringLiteral("Could not copy %1").arg(info.fileName());
            return false;
        }
        QFile::setPermissions(target, QFile::permissions(target) | QFileDevice::WriteOwner);
        pathToRel.insert(path, relative);
        QJsonObject s{
            {QStringLiteral("kind"), QStringLiteral("file")},
            {QStringLiteral("asset"), relative},
            {QStringLiteral("name"), info.fileName()},
        };
        const QString suffix = info.suffix().toLower();
        const bool image = suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
            || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
            || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif");
        if (image) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize size = reader.size();
            s.insert(QStringLiteral("kind"), QStringLiteral("image"));
            if (!size.isValid() || size.width() <= 0 || size.height() <= 0) {
                if (error) *error = QStringLiteral("Image source is unreadable: %1")
                                        .arg(info.fileName());
                return false;
            }
            s.insert(QStringLiteral("width"), size.width());
            s.insert(QStringLiteral("height"), size.height());
        } else if (suffix == QLatin1String("pdf")) {
            s.insert(QStringLiteral("kind"), QStringLiteral("pdf"));
            QPdfDocument pdf;
            if (pdf.load(path) != QPdfDocument::Error::None || pdf.pageCount() <= 0) {
                if (error) *error = QStringLiteral("PDF source could not be opened for export: %1")
                                        .arg(info.fileName());
                return false;
            }
            dir.mkpath(QStringLiteral("sources/pages"));
            QJsonObject pages;
            QList<int> wanted(usedPages.value(path).begin(), usedPages.value(path).end());
            std::sort(wanted.begin(), wanted.end());
            for (int page : std::as_const(wanted)) {
                if (page < 0 || page >= pdf.pageCount()) {
                    if (error) *error = QStringLiteral("PDF source %1 has no page %2 for a live window")
                                            .arg(info.fileName()).arg(page + 1);
                    return false;
                }
                const QSizeF points = pdf.pagePointSize(page);
                if (points.width() <= 0 || points.height() <= 0) {
                    if (error) *error = QStringLiteral("PDF source %1 page %2 has invalid page size")
                                            .arg(info.fileName()).arg(page + 1);
                    return false;
                }
                qreal scale = 2.0;
                const qreal largest = qMax(points.width(), points.height()) * scale;
                if (largest > 2400.0) scale *= 2400.0 / largest;
                const QSize px(qMax(1, qRound(points.width() * scale)),
                               qMax(1, qRound(points.height() * scale)));
                QPdfDocumentRenderOptions options;
                options.setScaledSize(px);
                const QImage rendered = pdf.render(page, px, options);
                if (rendered.isNull()) {
                    if (error) *error = QStringLiteral("PDF source %1 page %2 could not be rendered")
                                            .arg(info.fileName()).arg(page + 1);
                    return false;
                }
                QString pageName = uniqueExportName(
                    info.completeBaseName() + QStringLiteral("-p%1.png").arg(page + 1),
                    usedPageNames);
                const QString pageRel = QStringLiteral("sources/pages/") + pageName;
                if (!rendered.save(dir.filePath(pageRel), "PNG")) {
                    if (error) *error = QStringLiteral("Could not write rendered page %1 for %2")
                                            .arg(page + 1).arg(info.fileName());
                    return false;
                }
                pages.insert(QString::number(page), QJsonObject{
                    {QStringLiteral("asset"), pageRel},
                    {QStringLiteral("width"), points.width()},
                    {QStringLiteral("height"), points.height()},
                });
            }
            if (!pages.isEmpty()) s.insert(QStringLiteral("pages"), pages);
        }
        sourceMap.insert(relative, s);
    }

    CanvasWork current = canvas;
    current.stages.clear();
    current.alternatives.clear();
    const QJsonArray currentLinks = exportLinks(current, lookup);
    rewriteWorkSources(current, pathToRel);
    QJsonArray stageArray;
    for (StageExport &item : stages) {
        rewriteWorkSources(item.work, pathToRel);
        QJsonObject object = item.meta.toJson();
        object.insert(QStringLiteral("work"), workExportJson(item.work, item.links));
        stageArray.append(object);
    }
    QJsonArray altArray;
    for (AltExport &item : alternatives) {
        rewritePayloadSources(item.payload, pathToRel);
        QJsonArray objects;
        for (const CanvasObject &object : item.payload.objects) objects.append(objectExportJson(object));
        const QJsonArray &links = item.links;
        QJsonObject payload{
            {QStringLiteral("format"), 1},
            {QStringLiteral("kind"), QStringLiteral("alternative")},
            {QStringLiteral("group"), item.payload.group.toJson()},
            {QStringLiteral("objects"), objects},
            {QStringLiteral("links"), links},
        };
        QJsonObject object = item.meta.toJson();
        object.insert(QStringLiteral("payload"), payload);
        altArray.append(object);
    }

    const QJsonObject data{
        {QStringLiteral("format"), 1},
        {QStringLiteral("kind"), QStringLiteral("canvas-work")},
        {QStringLiteral("work"), workExportJson(current, currentLinks)},
        {QStringLiteral("stages"), stageArray},
        {QStringLiteral("alternatives"), altArray},
        {QStringLiteral("sources"), sourceMap},
    };
    const QJsonDocument dataDoc(data);

    QString html = QString::fromUtf8(resource(QStringLiteral("canvas_reader.html")));
    if (html.isEmpty()) {
        if (error) *error = QStringLiteral("Canvas reader resources are missing.");
        return false;
    }
    html.replace(QStringLiteral("{{TITLE}}"), current.displayTitle().toHtmlEscaped());
    html.replace(QStringLiteral("{{DATA}}"), jsonForScript(dataDoc));
    html.replace(QStringLiteral("{{SCRIPT}}"), QString::fromUtf8(resource(QStringLiteral("canvas_reader.js"))));

    const QByteArray htmlBytes = html.toUtf8();
    QSaveFile htmlFile(dir.filePath(QStringLiteral("work.html")));
    if (!htmlFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || htmlFile.write(htmlBytes) != htmlBytes.size() || !htmlFile.commit()) {
        if (error) *error = QStringLiteral("Could not write work.html.");
        return false;
    }
    QSaveFile jsonFile(dir.filePath(QStringLiteral("work.json")));
    const QByteArray jsonBytes = dataDoc.toJson(QJsonDocument::Indented);
    if (!jsonFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || jsonFile.write(jsonBytes) != jsonBytes.size() || !jsonFile.commit()) {
        if (error) *error = QStringLiteral("Could not write work.json.");
        return false;
    }
    return true;
}
