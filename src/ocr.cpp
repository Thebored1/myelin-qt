#include "ocr.h"

#include "anchor.h"
#include "ocrlayout.h"
#include "ocroverlay.h"

#include <QCryptographicHash>
#include <QDir>
#include <QHash>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QStandardPaths>
#ifdef Q_OS_LINUX
#include <sys/inotify.h>
#include <unistd.h>
#include <cerrno>
#include <poll.h>
#endif

#include <sqlite3.h>

#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>
#include <tesseract/publictypes.h>
#include <tesseract/resultiterator.h>

#include <algorithm>
#include <cmath>
#include <memory>

#ifndef MYELIN_TESSDATA_DEFAULT
#define MYELIN_TESSDATA_DEFAULT ""
#endif

#ifdef MYELIN_OCR_SINGLE_THREAD
extern "C" void omp_set_num_threads(int num_threads);
#endif

namespace {

QString jsonString(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1String(key)).toString();
}

QJsonObject boxToJson(const QRectF &r)
{
    return QJsonObject{{QStringLiteral("x"), r.x()}, {QStringLiteral("y"), r.y()},
                       {QStringLiteral("w"), r.width()}, {QStringLiteral("h"), r.height()}};
}

QRectF boxFromJson(const QJsonValue &v)
{
    const QJsonObject o = v.toObject();
    return QRectF(o.value(QStringLiteral("x")).toDouble(),
                  o.value(QStringLiteral("y")).toDouble(),
                  o.value(QStringLiteral("w")).toDouble(),
                  o.value(QStringLiteral("h")).toDouble());
}

void appendUtf8(sqlite3_stmt *stmt, int index, const QByteArray &value)
{
    sqlite3_bind_text(stmt, index, value.constData(), int(value.size()), SQLITE_TRANSIENT);
}

QString tessdataCandidates()
{
    QStringList candidates;
    const QByteArray env = qgetenv("MYELIN_TESSDATA_PREFIX");
    if (!env.isEmpty()) candidates.append(QString::fromLocal8Bit(env));
    const QByteArray tessEnv = qgetenv("TESSDATA_PREFIX");
    if (!tessEnv.isEmpty()) candidates.append(QString::fromLocal8Bit(tessEnv));
    if (qEnvironmentVariableIsSet("MYELIN_TESSDATA_PREFIX")) candidates.removeDuplicates();
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) candidates.append(appData + QStringLiteral("/tessdata"));
    candidates.append(QStringLiteral(MYELIN_TESSDATA_DEFAULT));
    candidates.append(QStringLiteral("/usr/share/tesseract-ocr/5/tessdata"));
    candidates.append(QStringLiteral("/usr/share/tesseract-ocr/4.00/tessdata"));
    candidates.append(QStringLiteral("/usr/share/tessdata"));
    candidates.append(QStringLiteral("/usr/local/share/tessdata"));
    for (const QString &dir : std::as_const(candidates)) {
        if (dir.isEmpty()) continue;
        if (QFileInfo::exists(dir + QStringLiteral("/eng.traineddata"))) return dir;
    }
    return {};
}

QString wordTextCleanup(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c == QChar(0) || c == QChar(0xFFFE) || c == QChar(0xFEFF)) continue;
        if (c == QLatin1Char('\r') || c == QLatin1Char('\n')) {
            if (!out.isEmpty() && !out.endsWith(QLatin1Char(' '))) out += QLatin1Char(' ');
            continue;
        }
        out += c;
    }
    return out.trimmed();
}

QString classifyOcrParagraph(const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) return QStringLiteral("paragraph");
    if (t.size() <= 120 && !t.endsWith(QLatin1Char('.')) && !t.endsWith(QLatin1Char(','))
        && !t.endsWith(QLatin1Char(';')) && !t.contains(QLatin1Char('\n'))
        && (t.at(0).isUpper() || t.at(0).isDigit())) {
        return QStringLiteral("heading");
    }
    if (t.startsWith(QStringLiteral("•")) || t.startsWith(QStringLiteral("-"))
        || t.startsWith(QStringLiteral("*"))) {
        return QStringLiteral("list");
    }
    return QStringLiteral("paragraph");
}

} // namespace

bool OcrPage::valid() const
{
    return status == OcrStatus::Recognized
        && (!text.trimmed().isEmpty() || !visuals.isEmpty());
}

bool OcrPage::completed() const
{
    return status == OcrStatus::Recognized || status == OcrStatus::CompletedEmpty;
}

QVector<QRectF> OcrPage::boxesForRange(int start, int end) const
{
    QVector<QRectF> boxes;
    for (const OcrWord &word : words) {
        if (word.end <= start || word.start >= end) continue;
        if (word.box.isValid() && !word.box.isEmpty()) boxes.append(word.box);
    }
    return boxes;
}

QJsonObject OcrPage::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("page"), page);
    object.insert(QStringLiteral("status"), int(status));
    object.insert(QStringLiteral("page_w"), pageSize.width());
    object.insert(QStringLiteral("page_h"), pageSize.height());
    object.insert(QStringLiteral("text"), text);
    object.insert(QStringLiteral("recipe"), recipe);
    object.insert(QStringLiteral("engine"), engine);
    QJsonArray paras;
    for (const OcrParagraph &p : paragraphs) {
        paras.append(QJsonObject{
            {QStringLiteral("box"), boxToJson(p.box)},
            {QStringLiteral("text"), p.text},
            {QStringLiteral("start"), p.start},
            {QStringLiteral("end"), p.end},
            {QStringLiteral("kind"), p.kind},
            {QStringLiteral("confidence"), p.confidence},
        });
    }
    object.insert(QStringLiteral("paragraphs"), paras);
    QJsonArray wordsArray;
    for (const OcrWord &w : words) {
        wordsArray.append(QJsonObject{
            {QStringLiteral("box"), boxToJson(w.box)},
            {QStringLiteral("text"), w.text},
            {QStringLiteral("start"), w.start},
            {QStringLiteral("end"), w.end},
            {QStringLiteral("confidence"), w.confidence},
        });
    }
    object.insert(QStringLiteral("words"), wordsArray);
    QJsonArray visualArray;
    for (const QRectF &r : visuals) visualArray.append(boxToJson(r));
    object.insert(QStringLiteral("visuals"), visualArray);
    if (overlay) object.insert(QStringLiteral("overlay"), true);
    return object;
}

OcrPage OcrPage::fromJson(const QJsonObject &object)
{
    OcrPage result;
    result.page = object.value(QStringLiteral("page")).toInt();
    result.status = static_cast<OcrStatus>(object.value(QStringLiteral("status"))
                                               .toInt(int(OcrStatus::Recognized)));
    result.pageSize = QSizeF(object.value(QStringLiteral("page_w")).toDouble(),
                             object.value(QStringLiteral("page_h")).toDouble());
    result.text = object.value(QStringLiteral("text")).toString();
    result.recipe = object.value(QStringLiteral("recipe")).toString();
    result.engine = object.value(QStringLiteral("engine")).toString();
    result.overlay = object.value(QStringLiteral("overlay")).toBool();
    for (const QJsonValue &v : object.value(QStringLiteral("paragraphs")).toArray()) {
        const QJsonObject o = v.toObject();
        OcrParagraph p;
        p.box = boxFromJson(o.value(QStringLiteral("box")));
        p.text = o.value(QStringLiteral("text")).toString();
        p.start = o.value(QStringLiteral("start")).toInt();
        p.end = o.value(QStringLiteral("end")).toInt();
        p.kind = o.value(QStringLiteral("kind")).toString(QStringLiteral("paragraph"));
        p.confidence = o.value(QStringLiteral("confidence")).toInt();
        result.paragraphs.append(p);
    }
    for (const QJsonValue &v : object.value(QStringLiteral("words")).toArray()) {
        const QJsonObject o = v.toObject();
        OcrWord w;
        w.box = boxFromJson(o.value(QStringLiteral("box")));
        w.text = o.value(QStringLiteral("text")).toString();
        w.start = o.value(QStringLiteral("start")).toInt();
        w.end = o.value(QStringLiteral("end")).toInt();
        w.confidence = o.value(QStringLiteral("confidence")).toInt();
        result.words.append(w);
    }
    for (const QJsonValue &v : object.value(QStringLiteral("visuals")).toArray()) {
        result.visuals.append(boxFromJson(v));
    }
    return result;
}

namespace Ocr {

QString engineVersion()
{
    const char *version = tesseract::TessBaseAPI::Version();
    return version ? QString::fromLatin1(version) : QStringLiteral("unknown");
}

QString tessdataPath()
{
    return tessdataCandidates();
}

bool available(QString *error)
{
    const QString dir = tessdataPath();
    if (dir.isEmpty()) {
        if (error) *error = QStringLiteral("Tesseract language data (eng.traineddata) was not found.");
        return false;
    }
    return true;
}

QString trainedDataDigest(const QString &dataDir, const QString &lang)
{
    // Identity of the exact language bytes. Never trust path/size/mtime.
    // On Linux an inotify watch on the tessdata directory invalidates the
    // memoized digest whenever any file there changes (including an in-place
    // overwrite with restored mtime/size); otherwise the bytes are re-read on
    // every call. A cached digest is therefore always backed by a verified
    // file snapshot, not metadata.
    static QMutex cacheMutex;
    static QHash<QString, QByteArray> digestCache;
#ifdef Q_OS_LINUX
    static int inotifyFd = -2;
    static QHash<QString, int> dirWatches;
    static QHash<int, QString> watchDirs;
#endif

    const QStringList languages = lang.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    QByteArray combinedDigest;
    {
        QMutexLocker lock(&cacheMutex);
#ifdef Q_OS_LINUX
        auto invalidateAll = [&] {
            digestCache.clear();
        };
        if (inotifyFd == -2) {
            inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        }
        if (inotifyFd >= 0) {
            // Drain pending events before trusting any cached digest.
            for (;;) {
                alignas(struct inotify_event) char buffer[4096];
                const ssize_t n = ::read(inotifyFd, buffer, sizeof(buffer));
                if (n <= 0) break;
                invalidateAll();
                for (ssize_t off = 0; off + ssize_t(sizeof(struct inotify_event)) <= n;) {
                    const auto *event = reinterpret_cast<const struct inotify_event *>(buffer + off);
                    if (event->mask & IN_IGNORED) {
                        const QString dropped = watchDirs.take(event->wd);
                        if (!dropped.isEmpty()) dirWatches.remove(dropped);
                    }
                    off += ssize_t(sizeof(struct inotify_event)) + event->len;
                }
            }
            // Watch the tessdata directory currently used. A watch already
            // in place receives every modification; IN_IGNORED above drops it
            // if the directory is replaced so it is re-armed next call.
            if (!dataDir.isEmpty() && !dirWatches.contains(dataDir)) {
                const QByteArray dirBytes = QFile::encodeName(dataDir);
                const int wd = inotify_add_watch(
                    inotifyFd, dirBytes.constData(),
                    IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE
                        | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF);
                if (wd >= 0) {
                    dirWatches.insert(dataDir, wd);
                    watchDirs.insert(wd, dataDir);
                    invalidateAll();
                } else {
                    invalidateAll();
                }
            }
        } else {
            // No inotify (restricted sandbox): never risk a metadata cache.
            invalidateAll();
        }
#endif
        QCryptographicHash combined(QCryptographicHash::Sha256);
        for (const QString &component : languages) {
            const QString filePath = dataDir + QLatin1Char('/') + component
                + QStringLiteral(".traineddata");
            QByteArray digest;
            bool cached = false;
#ifndef Q_OS_LINUX
            // No reliable kernel change notification: hash actual bytes.
#else
            const auto cachedIt = digestCache.constFind(filePath);
            if (cachedIt != digestCache.cend()) {
                digest = cachedIt.value();
                cached = true;
            }
#endif
            if (!cached) {
                QFile file(filePath);
                if (!file.open(QIODevice::ReadOnly)) {
                    digest = QByteArrayLiteral("unreadable");
                } else {
                    QCryptographicHash hash(QCryptographicHash::Sha256);
                    if (hash.addData(&file)) digest = hash.result();
                    else digest = QByteArrayLiteral("unreadable");
                }
                digestCache.insert(filePath, digest);
            }
            const QByteArray nameBytes = component.toUtf8();
            combined.addData(QByteArrayLiteral("lang:"));
            combined.addData(QByteArray::number(nameBytes.size()));
            combined.addData(QByteArrayLiteral(":"));
            combined.addData(nameBytes);
            combined.addData(QByteArrayLiteral("|digest:"));
            combined.addData(digest);
        }
        combinedDigest = combined.result();
    }
    return QString::fromLatin1(combinedDigest.toHex());
}

// Everything but the picture-lettering pass; also the whole recipe before it.
QString pageRecipeForDigest(const QString &lang, const QString &dataHash)
{
    return QStringLiteral("tesseract|engine=%1|lang=%2|data=%3|dpi=%4|psm=auto|pre=gray8-alpha-white-autoinvert|pre_v=%5|orient=exif-auto+pdf-page-rotation|v=%6")
        .arg(engineVersion(), lang, dataHash).arg(kRenderDpi)
        .arg(kPreprocessVersion).arg(kRecipeVersion);
}

QString overlayRecipe()
{
    return QStringLiteral("|overlay=%1").arg(kOverlayVersion);
}

QString recipeForDigest(const QString &lang, const QString &dataHash)
{
    return pageRecipeForDigest(lang, dataHash) + overlayRecipe();
}

QString language()
{
    const QByteArray env = qgetenv("MYELIN_OCR_LANG");
    return env.isEmpty() ? QStringLiteral("eng") : QString::fromLocal8Bit(env);
}

QString recipe()
{
    const QString lang = language();
    return recipeForDigest(lang, trainedDataDigest(tessdataPath(), lang));
}

bool isImagePath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    static const QStringList suffixes{
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("gif"),
        QStringLiteral("tif"), QStringLiteral("tiff")
    };
    return suffixes.contains(suffix);
}

bool usesOcr(const QString &path)
{
    return path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive) || isImagePath(path);
}

bool documentChecked(const QString &path, const QByteArray &docSha, const QString &recipe)
{
    int pages = 1;
    if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        QPdfDocument document;
        if (document.load(path) != QPdfDocument::Error::None) return false;
        pages = document.pageCount();
    }
    return OcrCache::instance().checkedPages(docSha, recipe) >= pages;
}

bool needsOcr(const QString &nativeText)
{
    // Text-only fallback: anything under a few header/footer words is not a
    // usable native page. Geometry-aware OcrIndex additionally OCRs pages
    // with a large raster image even if a long native header/watermark crosses
    // this threshold.
    int alnum = 0;
    for (const QChar c : nativeText) {
        if (c.isLetterOrNumber()) ++alnum;
        if (alnum >= 64) return false;
    }
    return true;
}

QImage loadImage(const QString &path, QSize *pixelSize, QString *error)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    if (image.isNull()) {
        if (error) *error = reader.errorString();
        return {};
    }
    if (pixelSize) *pixelSize = image.size();
    return image;
}

QImage renderPdfPage(QPdfDocument &document, int page, int dpi)
{
    if (page < 0 || page >= document.pageCount()) return {};
    const QSizeF points = document.pagePointSize(page);
    if (points.width() <= 0 || points.height() <= 0) return {};
    const qreal scale = qreal(dpi) / 72.0;
    QSize target(qMax(1, qRound(points.width() * scale)),
                 qMax(1, qRound(points.height() * scale)));
    // Keep very large pages bounded: Tesseract is slow and memory-hungry at
    // huge sizes. 4800 px is plenty for a page of text (about 400 dpi on A4).
    const int largest = qMax(target.width(), target.height());
    if (largest > 4800) {
        const qreal shrink = 4800.0 / largest;
        target = QSize(qMax(1, qRound(target.width() * shrink)),
                       qMax(1, qRound(target.height() * shrink)));
    }
    QPdfDocumentRenderOptions options;
    options.setScaledSize(target);
    QImage image = document.render(page, target, options);
    if (image.isNull()) return {};
    return image;
}

QImage flattenOnWhite(const QImage &image)
{
    if (!image.hasAlphaChannel()) return image;
    QImage white(image.size(), QImage::Format_RGB32);
    white.fill(Qt::white);
    QPainter painter(&white);
    painter.drawImage(0, 0, image);
    return white;
}

tesseract::TessBaseAPI *threadEngine(const QString &dataDir, const QString &lang,
                                     const QString &dataDigest)
{
    // TessBaseAPI instances are not shared across threads. A thread-local
    // instance avoids paying the init cost for every page; access from
    // OcrCache is additionally serialized by its recognition mutex.
    struct Engine
    {
        std::unique_ptr<tesseract::TessBaseAPI> api;
        QString dataDir;
        QString lang;
        QString dataDigest;
    };
    static thread_local Engine engine;
    if (!engine.api || engine.dataDir != dataDir || engine.lang != lang
        || engine.dataDigest != dataDigest) {
        if (engine.api) {
            engine.api->End();
            engine.api.reset();
        }
        engine.api.reset(new tesseract::TessBaseAPI());
        if (engine.api->Init(dataDir.toUtf8().constData(), lang.toUtf8().constData(),
                             tesseract::OEM_LSTM_ONLY) != 0) {
            engine.api.reset();
            return nullptr;
        }
        engine.api->SetPageSegMode(tesseract::PSM_AUTO);
        engine.api->SetVariable("preserve_interword_spaces", "1");
        engine.api->SetVariable("debug_file", "/dev/null"); // "Empty page!!" on stderr
        // OCR is background work: one recognition at a time, one CPU core,
        // so typing, scrolling and PDF drag stay on the other cores.
        engine.api->SetVariable("tessedit_parallelize", "0");
        engine.dataDir = dataDir;
        engine.lang = lang;
        engine.dataDigest = dataDigest;
    }
    return engine.api.get();
}

struct CancelContext
{
    std::function<bool()> cancelled;
    bool fired = false;

    bool check()
    {
        if (!fired && cancelled && cancelled()) fired = true;
        return fired;
    }
    void watch(tesseract::ETEXT_DESC *monitor)
    {
        if (!cancelled) return;
        monitor->cancel = [](void *context, int) -> bool {
            return static_cast<CancelContext *>(context)->check();
        };
        monitor->cancel_this = this;
    }
};

namespace {

// Reads `region` (page units) of a contents page again as rows of text and
// puts them in place of what the page pass read there. The automatic page mode
// takes the columns apart and loses many of the numbers.
void readContents(tesseract::TessBaseAPI *api, const QImage &gray, const QRectF &region,
                  tesseract::ETEXT_DESC *monitor, CancelContext *cancel, OcrPage *page)
{
    const qreal sx = gray.width() / page->pageSize.width();
    const qreal sy = gray.height() / page->pageSize.height();
    const QRect pixels = QRectF(region.x() * sx, region.y() * sy, region.width() * sx, region.height() * sy)
                             .toAlignedRect().intersected(gray.rect());
    if (pixels.isEmpty()) return;
    // Twice the size: small figures (5 and 3, 1 and 7) come apart.
    const QImage large = gray.copy(pixels).scaled(pixels.size() * 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_Grayscale8);
    api->SetPageSegMode(tesseract::PSM_SINGLE_BLOCK);
    api->SetImage(large.constBits(), large.width(), large.height(), 1, large.bytesPerLine());
    api->SetSourceResolution(2 * kRenderDpi);
    const int failed = api->Recognize(monitor);
    api->SetPageSegMode(tesseract::PSM_AUTO);
    if (failed != 0 || cancel->check()) return;

    QVector<OcrWord> before;
    for (const OcrWord &word : std::as_const(page->words)) {
        if (region.contains(word.box.center())) before.append(word);
    }
    static const QString noise = QStringLiteral(".,:;_|~'`\"*-\u2018\u2019\u201C\u201D\u00B0\u2014");
    static const QRegularExpression plain(QStringLiteral("^[\\w.,()'\\x{2019}-]+$"),
                                          QRegularExpression::UseUnicodePropertiesOption);
    QVector<QVector<OcrWord>> rows;
    std::unique_ptr<tesseract::ResultIterator> it(api->GetIterator());
    if (!it) return;
    it->Begin();
    if (it->Empty(tesseract::RIL_WORD)) return;
    int count = 0;
    bool newRow = true;
    do {
        newRow = newRow || it->IsAtBeginningOf(tesseract::RIL_TEXTLINE);
        int l = 0, t = 0, r = 0, b = 0;
        if (!it->BoundingBox(tesseract::RIL_WORD, &l, &t, &r, &b)) continue;
        char *rawText = it->GetUTF8Text(tesseract::RIL_WORD);
        if (!rawText) continue;
        QString text = wordTextCleanup(QString::fromUtf8(rawText));
        delete[] rawText;
        // Specks of the scan read as punctuation on their own or stuck to a word.
        while (text.size() > 1 && (text.front() == QLatin1Char('_') || text.front() == QLatin1Char('.')
                                   || text.front() == QLatin1Char('='))) {
            text.remove(0, 1);
        }
        if (std::all_of(text.cbegin(), text.cend(), [](QChar c) { return noise.contains(c); })) continue;
        OcrWord word;
        word.text = text;
        word.confidence = qRound(it->Confidence(tesseract::RIL_WORD));
        word.box = QRectF((pixels.left() + l / 2.0) / sx, (pixels.top() + t / 2.0) / sy,
                          (r - l) / 2.0 / sx, (b - t) / 2.0 / sy);
        // Where the page pass read the same word more surely, or this one is
        // not a word at all ("[15" for "115"), its reading stands.
        for (const OcrWord &old : std::as_const(before)) {
            const QRectF shared = old.box.intersected(word.box);
            const QRectF both = old.box.united(word.box);
            if (shared.width() * shared.height() < 0.5 * both.width() * both.height()) continue;
            if ((!plain.match(text).hasMatch() && plain.match(old.text).hasMatch())
                || old.confidence > word.confidence + 20) {
                word.text = old.text;
                word.confidence = old.confidence;
            }
            break;
        }
        if (newRow) rows.append(QVector<OcrWord>());
        newRow = false;
        rows.last().append(word);
        ++count;
    } while (it->Next(tesseract::RIL_WORD));
    if (count * 10 < before.size() * 8) return; // read less than before: keep that

    // Rows into paragraphs: a gap between chapters separates them, and the
    // running head stands alone.
    QVector<qreal> heights;
    for (const QVector<OcrWord> &row : std::as_const(rows)) {
        for (const OcrWord &word : row) heights.append(word.box.height());
    }
    std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
    const qreal body = heights.at(heights.size() / 2);
    static const QRegularExpression head(QStringLiteral("^([ivxl]+|[0-9]+)?\\s*contents\\s*([a-z]{1,6}|[0-9]+)?$"),
                                         QRegularExpression::CaseInsensitiveOption);
    struct Piece { OcrParagraph para; QVector<OcrWord> words; };
    QVector<Piece> fresh;
    qreal bottom = 0;
    bool afterHead = false;
    // The page number at the end of a row: 4] is 41.
    static const QRegularExpression figures(QStringLiteral("^(?=.*[0-9])[0-9lI|\\]\\[O]{1,4}$"));
    for (QVector<OcrWord> &row : rows) {
        QString &last = row.last().text;
        if (!figures.match(last).hasMatch()) continue;
        for (QChar &c : last) {
            if (c == QLatin1Char('O')) c = QLatin1Char('0');
            else if (!c.isDigit()) c = QLatin1Char('1');
        }
    }
    for (int r = 0; r < rows.size(); ++r) {
        QRectF box;
        QStringList texts;
        for (const OcrWord &word : rows.at(r)) {
            box |= word.box;
            texts << word.text;
        }
        const bool isHead = r <= 1 && head.match(texts.join(QLatin1Char(' '))).hasMatch();
        if (fresh.isEmpty() || isHead || afterHead || box.top() - bottom > 1.2 * body) {
            fresh.append(Piece());
            fresh.last().para.kind = isHead ? QStringLiteral("paragraph") : QStringLiteral("listing");
        }
        afterHead = isHead;
        bottom = box.bottom();
        Piece &piece = fresh.last();
        for (int w = 0; w < rows.at(r).size(); ++w) {
            OcrWord word = rows.at(r).at(w);
            if (!piece.para.text.isEmpty()) piece.para.text += w == 0 ? QLatin1Char('\n') : QLatin1Char(' ');
            word.start = int(piece.para.text.size());
            piece.para.text += word.text;
            word.end = int(piece.para.text.size());
            piece.words.append(word);
            piece.para.confidence += word.confidence;
        }
        piece.para.box |= box;
    }
    // Rows of text the page pass took for a picture are text after all.
    page->visuals.removeIf([&](const QRectF &visual) {
        int inside = 0;
        for (const Piece &piece : std::as_const(fresh)) {
            for (const OcrWord &word : piece.words) {
                inside += word.confidence >= 60 && word.text.size() >= 2 && visual.contains(word.box.center()) ? 1 : 0;
            }
        }
        return inside >= 8;
    });
    for (Piece &piece : fresh) piece.para.confidence /= std::max(1, int(piece.words.size()));

    // The page again, with these paragraphs where the old ones began.
    QVector<Piece> pieces;
    bool placed = false;
    auto place = [&] {
        if (!placed) pieces += fresh;
        placed = true;
    };
    for (const OcrParagraph &para : std::as_const(page->paragraphs)) {
        Piece piece{para, {}};
        for (const OcrWord &word : std::as_const(page->words)) {
            if (word.start < para.start || word.end > para.end) continue;
            piece.words.append(word);
            piece.words.last().start -= para.start;
            piece.words.last().end -= para.start;
        }
        if (region.contains(para.box.center())) place();
        else pieces.append(piece);
    }
    place();
    page->text.clear();
    page->paragraphs.clear();
    page->words.clear();
    for (Piece &piece : pieces) {
        if (!page->text.isEmpty()) page->text += QStringLiteral("\n\n");
        const int base = int(page->text.size());
        piece.para.start = base;
        piece.para.end = base + int(piece.para.text.size());
        page->text += piece.para.text;
        page->paragraphs.append(piece.para);
        for (OcrWord word : std::as_const(piece.words)) {
            word.start += base;
            word.end += base;
            page->words.append(word);
        }
    }
}

} // namespace

OcrPage recognize(const QImage &image, const QSizeF &pageSize, int pageIndex,
                  std::function<bool()> cancelled)
{
    OcrPage result;
    result.status = OcrStatus::Failed;
    result.page = pageIndex;
    result.pageSize = pageSize;
    result.engine = engineVersion();
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return result;

    const QString dataDir = tessdataPath();
    if (dataDir.isEmpty()) return result;
    const QString lang = language();
    const QString dataDigest = trainedDataDigest(dataDir, lang);
    result.recipe = recipeForDigest(lang, dataDigest);

    // Tesseract's raw-image API expects one byte per pixel.
    QImage flattened = flattenOnWhite(image);
    if (flattened.format() != QImage::Format_Grayscale8) {
        flattened = flattened.convertToFormat(QImage::Format_Grayscale8);
    }
    if (flattened.isNull()) return result;
    {
        // Dark-mode chats/code editors are first-class screenshots: invert
        // light-on-dark content before Tesseract's recognition pass while
        // keeping the source image and word boxes in their original space.
        const int stepX = qMax(1, flattened.width() / 64);
        const int stepY = qMax(1, flattened.height() / 64);
        quint64 sum = 0;
        quint64 count = 0;
        for (int y = 0; y < flattened.height(); y += stepY) {
            const uchar *line = flattened.constScanLine(y);
            for (int x = 0; x < flattened.width(); x += stepX) {
                sum += line[x];
                ++count;
            }
        }
        if (count > 0 && sum / count < 128) flattened.invertPixels();
    }

    tesseract::TessBaseAPI *api = threadEngine(dataDir, lang, dataDigest);
    if (!api) return result;
#ifdef MYELIN_OCR_SINGLE_THREAD
    omp_set_num_threads(1);
#endif
    api->SetImage(flattened.constBits(), flattened.width(), flattened.height(), 1,
                  flattened.bytesPerLine());
    api->SetSourceResolution(kRenderDpi);
    CancelContext cancelContext{std::move(cancelled)};
    tesseract::ETEXT_DESC monitor;
    cancelContext.watch(&monitor);
    if (cancelContext.check()) {
        result.status = OcrStatus::Cancelled;
        return result;
    }
    const int recognizeResult = api->Recognize(&monitor);
    if (cancelContext.check()) {
        result.status = OcrStatus::Cancelled;
        return result;
    }
    if (recognizeResult != 0) return result;

    const qreal scaleX = pageSize.width() > 0 ? pageSize.width() / image.width() : 1.0;
    const qreal scaleY = pageSize.height() > 0 ? pageSize.height() / image.height() : 1.0;
    auto mapBox = [scaleX, scaleY, pageSize](int l, int t, int r, int b) {
        QRectF box(l * scaleX, t * scaleY, (r - l) * scaleX, (b - t) * scaleY);
        return box.intersected(QRectF(QPointF(0, 0), pageSize));
    };

    // Non-text layout blocks become visual crops (figures, tables, equations,
    // diagrams). This reuses the same visual/block crop mechanism as native
    // PDFs instead of OCR-ing diagrams as prose.
    {
        std::unique_ptr<tesseract::ResultIterator> it(api->GetIterator());
        if (it) {
            it->Begin();
            if (!it->Empty(tesseract::RIL_BLOCK)) {
                do {
                    const tesseract::PolyBlockType type = it->BlockType();
                    int l = 0, t = 0, r = 0, b = 0;
                    if (!it->BoundingBox(tesseract::RIL_BLOCK, &l, &t, &r, &b)) continue;
                    const QRectF box = mapBox(l, t, r, b);
                    if (box.width() < 4 || box.height() < 4) continue;
                    bool visual = type == tesseract::PT_TABLE || type == tesseract::PT_EQUATION
                        || tesseract::PTIsImageType(type) || type == tesseract::PT_UNKNOWN
                        || type == tesseract::PT_NOISE;
                    if (!visual) continue;
                    if (type == tesseract::PT_UNKNOWN || type == tesseract::PT_NOISE) {
                        char *raw = it->GetUTF8Text(tesseract::RIL_BLOCK);
                        const QString blockText = raw ? QString::fromUtf8(raw).trimmed() : QString();
                        delete[] raw;
                        if (!blockText.isEmpty()) continue;
                    }
                    result.visuals.append(box);
                } while (it->Next(tesseract::RIL_BLOCK));
            }
        }
    }

    QVector<OcrParagraph> paragraphs;
    QVector<OcrWord> words;
    QString paraText;
    QRectF paraBox;
    int paraConfSum = 0;
    int paraConfCount = 0;
    QVector<OcrWord> paraWords;
    bool havePara = false;
    int blockL = -1, blockT = -1, blockR = -1, blockB = -1;

    auto flushParagraph = [&] {
        while (!paraText.isEmpty()
               && (paraText.endsWith(QLatin1Char('\n')) || paraText.endsWith(QLatin1Char(' ')))) {
            paraText.chop(1);
        }
        while (!paraText.isEmpty() && paraText.startsWith(QLatin1Char(' '))) paraText.remove(0, 1);
        if (paraText.trimmed().isEmpty()) {
            paraText.clear();
            paraWords.clear();
            paraBox = QRectF();
            paraConfSum = 0;
            paraConfCount = 0;
            havePara = false;
            return;
        }
        const int base = result.text.size() + (result.text.isEmpty() ? 0 : 2);
        if (!result.text.isEmpty()) result.text += QStringLiteral("\n\n");
        OcrParagraph p;
        p.text = paraText;
        p.start = base;
        p.end = base + paraText.size();
        p.box = paraBox;
        p.kind = classifyOcrParagraph(paraText);
        p.confidence = paraConfCount > 0 ? qRound(double(paraConfSum) / paraConfCount) : 0;
        result.text += paraText;
        for (const OcrWord &w : std::as_const(paraWords)) {
            OcrWord adjusted = w;
            adjusted.start = w.start + base;
            adjusted.end = w.end + base;
            words.append(adjusted);
        }
        paragraphs.append(p);
        paraText.clear();
        paraWords.clear();
        paraBox = QRectF();
        paraConfSum = 0;
        paraConfCount = 0;
        havePara = false;
    };

    {
        std::unique_ptr<tesseract::ResultIterator> it(api->GetIterator());
        if (it) {
            it->Begin();
            if (!it->Empty(tesseract::RIL_WORD)) {
                bool firstWord = true;
                do {
                    const tesseract::PolyBlockType blockType = it->BlockType();
                    // Tables, images and equations stay visual crops.
                    if (blockType == tesseract::PT_TABLE || blockType == tesseract::PT_EQUATION
                        || tesseract::PTIsImageType(blockType)) {
                        continue;
                    }
                    int l = 0, t = 0, r = 0, b = 0;
                    if (!it->BoundingBox(tesseract::RIL_WORD, &l, &t, &r, &b)) continue;
                    char *raw = it->GetUTF8Text(tesseract::RIL_WORD);
                    if (!raw) continue;
                    const QString wordText = wordTextCleanup(QString::fromUtf8(raw));
                    delete[] raw;
                    if (wordText.isEmpty()) continue;
                    const int confidence = qRound(it->Confidence(tesseract::RIL_WORD));
                    if (confidence < 15 && wordText.size() <= 1) continue;
                    const QRectF box = mapBox(l, t, r, b);
                    if (box.width() <= 0 || box.height() <= 0) continue;

                    int bl = 0, bt = 0, br = 0, bb = 0;
                    const bool haveBlock = it->BoundingBox(tesseract::RIL_BLOCK, &bl, &bt, &br, &bb);
                    const bool blockChanged = havePara && haveBlock
                        && (bl != blockL || bt != blockT || br != blockR || bb != blockB);
                    const bool newParagraph = havePara
                        && (it->IsAtBeginningOf(tesseract::RIL_PARA) || blockChanged);
                    if (newParagraph) flushParagraph();
                    if (!havePara) {
                        havePara = true;
                        blockL = bl;
                        blockT = bt;
                        blockR = br;
                        blockB = bb;
                    }
                    const bool newLine = !paraText.isEmpty()
                        && it->IsAtBeginningOf(tesseract::RIL_TEXTLINE);
                    if (!paraText.isEmpty()) paraText += newLine ? QLatin1Char('\n') : QLatin1Char(' ');
                    const int localStart = int(paraText.size());
                    paraText += wordText;
                    const int localEnd = int(paraText.size());
                    OcrWord word;
                    word.box = box;
                    word.text = wordText;
                    word.start = localStart;
                    word.end = localEnd;
                    word.confidence = confidence;
                    paraWords.append(word);
                    paraBox = paraBox.isNull() ? box : paraBox.united(box);
                    paraConfSum += confidence;
                    ++paraConfCount;
                    firstWord = false;
                } while (it->Next(tesseract::RIL_WORD));
                Q_UNUSED(firstWord);
            }
        }
    }
    flushParagraph();

    result.paragraphs = std::move(paragraphs);
    result.words = std::move(words);

    // A full-page background classified as an image is not a figure; drop it
    // when OCR found real text on the page. Also merge overlapping visual
    // blocks so a table/diagram is one crop.
    if (!result.text.trimmed().isEmpty()) {
        const qreal pageArea = pageSize.width() * pageSize.height();
        if (pageArea > 0) {
            for (int i = result.visuals.size() - 1; i >= 0; --i) {
                const QRectF &r = result.visuals.at(i);
                if (r.width() * r.height() >= pageArea * 0.6) result.visuals.removeAt(i);
            }
        }
    }
    QVector<QRectF> merged;
    for (const QRectF &raw : std::as_const(result.visuals)) {
        QRectF r = raw;
        bool mergedInto = false;
        for (int i = 0; i < merged.size(); ++i) {
            if (merged.at(i).adjusted(-4, -4, 4, 4).intersects(r)) {
                merged[i] = merged.at(i).united(r);
                mergedInto = true;
                break;
            }
        }
        if (!mergedInto) merged.append(r);
    }
    result.visuals = merged;
    if (pageSize.width() > 0 && pageSize.height() > 0) {
        OcrPage probe = result;
        probe.status = OcrStatus::Recognized;
        const QVector<QRectF> contents = OcrLayout::contentsRegions(probe);
        for (const QRectF &region : contents) {
            readContents(api, flattened, region, &monitor, &cancelContext, &result);
            if (cancelContext.check()) {
                result.status = OcrStatus::Cancelled;
                return result;
            }
        }
    }
    result.status = (!result.text.trimmed().isEmpty() || !result.paragraphs.isEmpty()
                     || !result.visuals.isEmpty())
        ? OcrStatus::Recognized : OcrStatus::CompletedEmpty;
    return result;
}

OcrPage recognizePicture(const QImage &image, const QSizeF &pageSize, int pageIndex,
                         std::function<bool()> cancelled)
{
    OcrPage result = recognize(image, pageSize, pageIndex, cancelled);
    if (!result.completed() || !result.text.trimmed().isEmpty()) return result;

    const QString dataDir = tessdataPath();
    const QString lang = language();
    tesseract::TessBaseAPI *api = threadEngine(dataDir, lang, trainedDataDigest(dataDir, lang));
    const QImage rgb = flattenOnWhite(image).convertToFormat(QImage::Format_RGB32);
    if (!api || rgb.isNull()) return result;

    // Twice the size reads thin lettering best; photos are held to 6 MP per
    // reading so one picture never keeps the worker for long.
    const qreal scale = qMin(2.0, std::sqrt(6e6 / (qreal(rgb.width()) * rgb.height())));
    CancelContext cancelContext{std::move(cancelled)};
    auto read = [&](bool light, int threshold) {
        QVector<OcrWord> words;
        const QImage mask = OcrOverlay::mask(rgb, light, threshold, scale);
        if (mask.isNull()) return words;
        api->SetImage(mask.constBits(), mask.width(), mask.height(), 1, int(mask.bytesPerLine()));
        api->SetSourceResolution(kRenderDpi);
        tesseract::ETEXT_DESC monitor;
        cancelContext.watch(&monitor);
        if (api->Recognize(&monitor) != 0 || cancelContext.check()) return words;
        std::unique_ptr<tesseract::ResultIterator> it(api->GetIterator());
        if (!it) return words;
        it->Begin();
        if (it->Empty(tesseract::RIL_WORD)) return words;
        do {
            int l = 0, t = 0, r = 0, b = 0;
            if (!it->BoundingBox(tesseract::RIL_WORD, &l, &t, &r, &b)) continue;
            const std::unique_ptr<char[]> raw(it->GetUTF8Text(tesseract::RIL_WORD));
            OcrWord word;
            word.text = raw ? wordTextCleanup(QString::fromUtf8(raw.get())) : QString();
            if (word.text.isEmpty()) continue;
            word.confidence = qRound(it->Confidence(tesseract::RIL_WORD));
            word.box = QRectF(QPointF(l, t) / scale, QPointF(r, b) / scale)
                           .translated(-OcrOverlay::kMargin, -OcrOverlay::kMargin)
                           .intersected(QRectF(rgb.rect()));
            if (!word.box.isEmpty()) words.append(word);
        } while (it->Next(tesseract::RIL_WORD));
        return words;
    };
    QVector<QVector<OcrWord>> readings[2];
    api->SetPageSegMode(tesseract::PSM_SPARSE_TEXT);
    for (const bool light : {true, false}) {
        for (const int threshold : OcrOverlay::kThresholds) {
            if (cancelContext.check()) break;
            readings[light ? 0 : 1].append(read(light, threshold));
        }
    }
    api->SetPageSegMode(tesseract::PSM_AUTO);
    api->Clear();
    if (cancelContext.check()) {
        result.status = OcrStatus::Cancelled;
        return result;
    }

    QVector<OcrWord> words = OcrOverlay::choose(readings[0], readings[1]);
    if (words.isEmpty()) return result;
    const qreal scaleX = pageSize.width() > 0 ? pageSize.width() / rgb.width() : 1.0;
    const qreal scaleY = pageSize.height() > 0 ? pageSize.height() / rgb.height() : 1.0;
    for (OcrWord &word : words) {
        word.box = QRectF(word.box.x() * scaleX, word.box.y() * scaleY,
                          word.box.width() * scaleX, word.box.height() * scaleY);
    }
    OcrOverlay::compose(words, &result);
    result.overlay = true;
    if (result.visuals.isEmpty()) result.visuals.append(QRectF(QPointF(0, 0), pageSize));
    result.status = OcrStatus::Recognized;
    return result;
}

} // namespace Ocr

OcrCache &OcrCache::instance()
{
    static OcrCache cache;
    return cache;
}

OcrCache::OcrCache()
    : m_mutex(new QMutex)
    , m_recognizeMutex(new QMutex)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    m_path = dir.isEmpty() ? QStringLiteral("ocr.sqlite")
                           : dir + QStringLiteral("/ocr.sqlite");
}

OcrCache::~OcrCache()
{
    {
        QMutexLocker lock(m_mutex);
        closeLocked();
    }
    delete m_mutex;
    delete m_recognizeMutex;
}

void OcrCache::setDatabasePath(const QString &path)
{
    QMutexLocker lock(m_mutex);
    if (m_path == path && m_db) return;
    closeLocked();
    m_path = path;
}

bool OcrCache::openLocked(QString *error) const
{
    if (m_db) return true;
    if (m_path.isEmpty()) {
        if (error) *error = QStringLiteral("No OCR cache path.");
        return false;
    }
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    if (sqlite3_open_v2(m_path.toUtf8().constData(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(m_db, 3000);
    const char *schema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA temp_store = MEMORY;
PRAGMA cache_size = -8192;
CREATE TABLE IF NOT EXISTS ocr_pages(
    doc_sha BLOB NOT NULL,
    page INTEGER NOT NULL,
    recipe TEXT NOT NULL,
    data TEXT NOT NULL,
    PRIMARY KEY(doc_sha, page));
CREATE TABLE IF NOT EXISTS ocr_docs(
    doc_sha BLOB PRIMARY KEY,
    recipe TEXT NOT NULL,
    page_count INTEGER NOT NULL DEFAULT 0);
)SQL";
    if (sqlite3_exec(m_db, schema, nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        closeLocked();
        return false;
    }
    migrateLocked();
    return true;
}

// 0 -> 1: the picture-lettering pass joined the recipe. It changes nothing for
// pages that have text or belong to a multi-page document, so those keep their
// recognized page under the new recipe; single pages without text (every image
// page OCR read nothing in) are read again.
void OcrCache::migrateLocked() const
{
    sqlite3_stmt *stmt = nullptr;
    int version = 0;
    if (sqlite3_prepare_v2(m_db, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK
        && sqlite3_step(stmt) == SQLITE_ROW) {
        version = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    if (version < 1) migrateOverlayLocked();
    if (version < 2) migrateContentsLocked();
}

// 1 -> 2: tables of contents are read a second time, row by row. Only their
// pages are dropped, to be read again; every other page stays.
void OcrCache::migrateContentsLocked() const
{
    sqlite3_stmt *stmt = nullptr;
    struct Row { QByteArray sha; int page; };
    QVector<Row> contents;
    // Parsing every cached page would take seconds: contents pages say so.
    if (sqlite3_prepare_v2(m_db, "SELECT doc_sha, page, data FROM ocr_pages WHERE instr(lower(data), 'contents') > 0",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        sqlite3_finalize(stmt);
        return;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QByteArray data(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 2)),
                              sqlite3_column_bytes(stmt, 2));
        const OcrPage page = OcrPage::fromJson(QJsonDocument::fromJson(data).object());
        if (OcrLayout::contentsRegions(page).isEmpty()) continue;
        contents.append({QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
                                    sqlite3_column_bytes(stmt, 0)), sqlite3_column_int(stmt, 1)});
    }
    sqlite3_finalize(stmt);
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return;
    bool ok = true;
    for (const Row &row : std::as_const(contents)) {
        stmt = nullptr;
        ok = ok && sqlite3_prepare_v2(m_db, "DELETE FROM ocr_pages WHERE doc_sha = ?1 AND page = ?2", -1,
                                      &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            sqlite3_bind_blob(stmt, 1, row.sha.constData(), int(row.sha.size()), SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, row.page);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
        }
        sqlite3_finalize(stmt);
    }
    ok = ok && sqlite3_exec(m_db, "PRAGMA user_version = 2; COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
}

void OcrCache::migrateOverlayLocked() const
{
    sqlite3_stmt *stmt = nullptr;
    const QString recipe = Ocr::recipe();
    const QString suffix = Ocr::overlayRecipe();
    const QByteArray now = recipe.toUtf8();
    const QByteArray before = recipe.chopped(suffix.size()).toUtf8();
    bool ok = sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) return; // busy: the next open migrates
    for (const char *sql : {
             "UPDATE ocr_pages SET recipe = ?1 WHERE recipe = ?2 AND NOT ("
             "(data = '' OR instr(data, '\"words\":[]') > 0) AND page = 0 AND doc_sha IN "
             "(SELECT doc_sha FROM ocr_pages GROUP BY doc_sha HAVING count(*) = 1))",
             "UPDATE ocr_docs SET recipe = ?1 WHERE recipe = ?2"}) {
        stmt = nullptr;
        ok = ok && sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK;
        if (ok) {
            appendUtf8(stmt, 1, now);
            appendUtf8(stmt, 2, before);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
        }
        sqlite3_finalize(stmt);
    }
    ok = ok && sqlite3_exec(m_db, "PRAGMA user_version = 1; COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
}

void OcrCache::closeLocked() const
{
    if (!m_db) return;
    sqlite3_wal_checkpoint_v2(m_db, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
    sqlite3_close(m_db);
    m_db = nullptr;
}

bool OcrCache::page(const QByteArray &docSha, int pageNumber, OcrPage *out,
                    const QString &recipe) const
{
    if (!out || docSha.size() != 32 || pageNumber < 0) return false;
    const QString currentRecipe = recipe.isEmpty() ? Ocr::recipe() : recipe;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT recipe, data FROM ocr_pages WHERE doc_sha = ?1 AND page = ?2", -1,
        &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, pageNumber);
    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const QByteArray recipe = QByteArray(
            reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)),
            sqlite3_column_bytes(stmt, 0));
        if (recipe == currentRecipe.toUtf8()) {
            const QByteArray data(
                reinterpret_cast<const char *>(sqlite3_column_text(stmt, 1)),
                sqlite3_column_bytes(stmt, 1));
            const QJsonDocument json = QJsonDocument::fromJson(data);
            if (json.isObject()) {
                // The cache holds Tesseract's raw page; readers get the
                // layout-repaired page (cheap, deterministic, no re-OCR).
                OcrPage result = OcrLayout::refine(OcrPage::fromJson(json.object()));
                if (result.valid()) {
                    *out = result;
                    found = true;
                }
            }
        }
    }
    sqlite3_finalize(stmt);
    return found;
}

bool OcrCache::checked(const QByteArray &docSha, int pageNumber,
                       const QString &recipe) const
{
    if (docSha.size() != 32 || pageNumber < 0) return false;
    const QString currentRecipe = recipe.isEmpty() ? Ocr::recipe() : recipe;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT 1 FROM ocr_pages WHERE doc_sha = ?1 AND page = ?2 AND recipe = ?3", -1,
        &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, pageNumber);
    appendUtf8(stmt, 3, currentRecipe.toUtf8());
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

int OcrCache::checkedPages(const QByteArray &docSha, const QString &recipe) const
{
    if (docSha.size() != 32) return 0;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return 0;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT count(*) FROM ocr_pages WHERE doc_sha = ?1 AND recipe = ?2",
                       -1, &stmt, nullptr);
    if (!stmt) return 0;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    appendUtf8(stmt, 2, recipe.toUtf8());
    const int count = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    return count;
}

bool OcrCache::hasOcrPages(const QByteArray &docSha, const QString &recipe) const
{
    if (docSha.size() != 32) return false;
    const QString currentRecipe = recipe.isEmpty() ? Ocr::recipe() : recipe;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT 1 FROM ocr_docs WHERE doc_sha = ?1 AND recipe = ?2 LIMIT 1", -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    appendUtf8(stmt, 2, currentRecipe.toUtf8());
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

bool OcrCache::stats(int *docCount, int *pageCount) const
{
    if (docCount) *docCount = 0;
    if (pageCount) *pageCount = 0;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    auto queryCount = [this](const char *sql) {
        sqlite3_stmt *stmt = nullptr;
        int count = 0;
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
            if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
        return count;
    };
    // Pages skipped because a native text layer was usable are cached as an
    // empty row; they are not OCR'd pages and must not inflate the status count
    // (it used to show "1 docs (4 pages)" for one image + a 3-page text PDF).
    if (docCount) *docCount = queryCount("SELECT count(*) FROM ocr_docs");
    if (pageCount) *pageCount = queryCount("SELECT count(*) FROM ocr_pages WHERE length(data) > 0");
    return true;
}

bool OcrCache::storeSkipped(const QByteArray &docSha, int pageNumber, const QString &recipe)
{
    if (docSha.size() != 32 || pageNumber < 0) return false;
    const QString currentRecipe = recipe.isEmpty() ? Ocr::recipe() : recipe;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR REPLACE INTO ocr_pages(doc_sha, page, recipe, data) VALUES (?1, ?2, ?3, ?4)",
        -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, pageNumber);
    appendUtf8(stmt, 3, currentRecipe.toUtf8());
    sqlite3_bind_text(stmt, 4, "", 0, SQLITE_STATIC);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool OcrCache::storePage(const QByteArray &docSha, const OcrPage &pageData, QString *error)
{
    if (docSha.size() != 32 || !pageData.valid()) return false;
    QMutexLocker lock(m_mutex);
    if (!openLocked(error)) return false;
    const QByteArray json = QJsonDocument(pageData.toJson()).toJson(QJsonDocument::Compact);
    const QString currentRecipe = pageData.recipe.isEmpty() ? Ocr::recipe() : pageData.recipe;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR REPLACE INTO ocr_pages(doc_sha, page, recipe, data) VALUES (?1, ?2, ?3, ?4)",
        -1, &stmt, nullptr);
    if (!stmt) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, pageData.page);
    appendUtf8(stmt, 3, currentRecipe.toUtf8());
    sqlite3_bind_text(stmt, 4, json.constData(), int(json.size()), SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    if (!ok && error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
    sqlite3_finalize(stmt);
    if (!ok) return false;
    sqlite3_stmt *doc = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT INTO ocr_docs(doc_sha, recipe, page_count) VALUES (?1, ?2, 1) "
        "ON CONFLICT(doc_sha) DO UPDATE SET recipe = excluded.recipe, "
        "page_count = max(page_count, 1)", -1, &doc, nullptr);
    if (doc) {
        sqlite3_bind_blob(doc, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
        appendUtf8(doc, 2, currentRecipe.toUtf8());
        sqlite3_step(doc);
        sqlite3_finalize(doc);
    }
    return true;
}

OcrPage OcrCache::ensurePdfPage(QPdfDocument &document, const QString &path,
                                const QByteArray &docSha, int pageNumber,
                                const QSizeF &pageSize, QString *error)
{
    Q_UNUSED(path);
    OcrPage cached;
    if (page(docSha, pageNumber, &cached)) return cached;
    if (docSha.size() != 32) {
        if (error) *error = QStringLiteral("Missing source hash for OCR.");
        return {};
    }
    QMutexLocker recognizeLock(m_recognizeMutex);
    if (page(docSha, pageNumber, &cached)) return cached;
    if (!Ocr::available(error)) return {};
    const QImage image = Ocr::renderPdfPage(document, pageNumber);
    if (image.isNull()) {
        if (error) *error = QStringLiteral("Could not render the page for OCR.");
        return {};
    }
    OcrPage result = Ocr::recognize(image, pageSize, pageNumber);
    result.page = pageNumber;
    result.pageSize = pageSize;
    if (result.status == OcrStatus::Recognized) {
        QString storeError;
        if (!storePage(docSha, result, &storeError)) {
            if (error) *error = storeError;
        }
    } else if (result.status == OcrStatus::CompletedEmpty) {
        storeSkipped(docSha, pageNumber, result.recipe);
    } else {
        // Cancelled / failed: write nothing; the page must be retried.
        if (error) *error = result.status == OcrStatus::Cancelled
            ? QStringLiteral("OCR was cancelled.") : QStringLiteral("OCR failed.");
    }
    return OcrLayout::refine(result);
}

OcrPage OcrCache::ensureImagePage(const QString &path, const QByteArray &docSha, QString *error)
{
    OcrPage cached;
    if (page(docSha, 0, &cached)) return cached;
    if (docSha.size() != 32) {
        if (error) *error = QStringLiteral("Missing source hash for OCR.");
        return {};
    }
    QMutexLocker recognizeLock(m_recognizeMutex);
    if (page(docSha, 0, &cached)) return cached;
    if (!Ocr::available(error)) return {};
    QString loadError;
    const QImage image = Ocr::loadImage(path, nullptr, &loadError);
    if (image.isNull()) {
        if (error) *error = loadError.isEmpty() ? QStringLiteral("Could not read image.") : loadError;
        return {};
    }
    OcrPage result = Ocr::recognizePicture(image, QSizeF(image.width(), image.height()), 0);
    if (result.status == OcrStatus::Recognized) {
        QString storeError;
        if (!storePage(docSha, result, &storeError)) {
            if (error) *error = storeError;
        }
    } else if (result.status == OcrStatus::CompletedEmpty) {
        storeSkipped(docSha, 0, result.recipe);
    } else {
        if (error) *error = result.status == OcrStatus::Cancelled
            ? QStringLiteral("OCR was cancelled.") : QStringLiteral("OCR failed.");
    }
    return OcrLayout::refine(result);
}

bool OcrCache::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed)
{
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    if (sqlite3_exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_ocr_docs(sha BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE; DELETE FROM keep_ocr_docs;", nullptr, nullptr, nullptr)
        != SQLITE_OK) {
        return false;
    }
    sqlite3_stmt *insert = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_ocr_docs(sha) VALUES (?1)", -1,
                       &insert, nullptr);
    if (!insert) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    for (const QByteArray &sha : keep) {
        if (sha.size() != 32) continue;
        sqlite3_bind_blob(insert, 1, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
        sqlite3_step(insert);
        sqlite3_reset(insert);
    }
    sqlite3_finalize(insert);
    const int before = sqlite3_total_changes(m_db);
    bool ok = sqlite3_exec(m_db,
        "DELETE FROM ocr_pages WHERE doc_sha NOT IN (SELECT sha FROM keep_ocr_docs);"
        "DELETE FROM ocr_docs WHERE doc_sha NOT IN (SELECT sha FROM keep_ocr_docs);",
        nullptr, nullptr, nullptr) == SQLITE_OK;
    const int orphans = sqlite3_total_changes(m_db) - before; // not the temp rows below
    ok = ok && sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_ocr_docs;",
                            nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
    if (ok && removed) *removed = orphans;
    return ok;
}
