#include "ocr.h"

#include "anchor.h"

#include <QDir>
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
    return !text.trimmed().isEmpty() || !visuals.isEmpty();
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
    return object;
}

OcrPage OcrPage::fromJson(const QJsonObject &object)
{
    OcrPage result;
    result.page = object.value(QStringLiteral("page")).toInt();
    result.pageSize = QSizeF(object.value(QStringLiteral("page_w")).toDouble(),
                             object.value(QStringLiteral("page_h")).toDouble());
    result.text = object.value(QStringLiteral("text")).toString();
    result.recipe = object.value(QStringLiteral("recipe")).toString();
    result.engine = object.value(QStringLiteral("engine")).toString();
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

bool looksLikeDocument(const QImage &image)
{
    // Cheap pre-flight before the expensive LSTM: scanned prose is light
    // paper with dark ink. Noise blocks, dark photographs and blank pages
    // would make Tesseract churn for seconds and steal CPU from the reader;
    // they stay visual crops instead.
    if (image.isNull()) return false;
    QImage rgbImage = image;
    if (rgbImage.hasAlphaChannel()) {
        QImage white(rgbImage.size(), QImage::Format_RGB32);
        white.fill(Qt::white);
        QPainter painter(&white);
        painter.drawImage(0, 0, rgbImage);
        painter.end();
        rgbImage = white;
    }
    const QSize small = rgbImage.size().scaled(64, 64, Qt::KeepAspectRatio);
    if (small.isEmpty()) return false;
    const QImage sample = rgbImage.scaled(small, Qt::IgnoreAspectRatio,
                                          Qt::FastTransformation).convertToFormat(QImage::Format_RGB32);
    qint64 light = 0;
    qint64 dark = 0;
    const qint64 total = qint64(sample.width()) * sample.height();
    if (total <= 0) return false;
    for (int y = 0; y < sample.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(sample.constScanLine(y));
        for (int x = 0; x < sample.width(); ++x) {
            const int r = qRed(line[x]);
            const int g = qGreen(line[x]);
            const int b = qBlue(line[x]);
            const int lum = (r * 299 + g * 587 + b * 114) / 1000;
            if (lum > 175) ++light;
            else if (lum < 110) ++dark;
        }
    }
    const double lightFraction = double(light) / double(total);
    const double darkFraction = double(dark) / double(total);
    return lightFraction >= 0.45 && darkFraction >= 0.0005 && darkFraction <= 0.55;
}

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

QString recipe()
{
    QString lang = QStringLiteral("eng");
    const QByteArray env = qgetenv("MYELIN_OCR_LANG");
    if (!env.isEmpty()) lang = QString::fromLocal8Bit(env);
    return QStringLiteral("tesseract|%1|%2|dpi=%3|psm=3|v=%4")
        .arg(engineVersion(), lang).arg(kRenderDpi).arg(kRecipeVersion);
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

bool needsOcr(const QString &nativeText)
{
    int meaningful = 0;
    for (const QChar c : nativeText) {
        if (c.isLetterOrNumber()) ++meaningful;
        if (meaningful >= 24) return false;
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

OcrPage recognize(const QImage &image, const QSizeF &pageSize, int pageIndex,
                  std::function<bool()> cancelled)
{
    OcrPage result;
    result.page = pageIndex;
    result.pageSize = pageSize;
    result.engine = engineVersion();
    result.recipe = recipe();
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return result;
    if (!looksLikeDocument(image)) return result;

    const QString dataDir = tessdataPath();
    if (dataDir.isEmpty()) return result;

    // Flatten alpha onto white and convert to 8-bit grayscale; Tesseract's
    // raw-image API expects one byte per pixel.
    QImage flattened = image;
    if (flattened.hasAlphaChannel()) {
        QImage white(flattened.size(), QImage::Format_RGB32);
        white.fill(Qt::white);
        QPainter painter(&white);
        painter.drawImage(0, 0, flattened);
        painter.end();
        flattened = white;
    }
    if (flattened.format() != QImage::Format_Grayscale8) {
        flattened = flattened.convertToFormat(QImage::Format_Grayscale8);
    }
    if (flattened.isNull()) return result;

    QString lang = QStringLiteral("eng");
    const QByteArray env = qgetenv("MYELIN_OCR_LANG");
    if (!env.isEmpty()) lang = QString::fromLocal8Bit(env);

    // TessBaseAPI instances are not shared across threads. A thread-local
    // instance avoids paying the init cost for every page; access from
    // OcrCache is additionally serialized by its recognition mutex.
    struct Engine
    {
        std::unique_ptr<tesseract::TessBaseAPI> api;
        QString dataDir;
        QString lang;
    };
    static thread_local Engine engine;
    if (!engine.api || engine.dataDir != dataDir || engine.lang != lang) {
        engine.api.reset(new tesseract::TessBaseAPI());
        if (engine.api->Init(dataDir.toUtf8().constData(), lang.toUtf8().constData(),
                             tesseract::OEM_LSTM_ONLY) != 0) {
            engine.api.reset();
            engine.dataDir = dataDir;
            engine.lang = lang;
            return result;
        }
        engine.api->SetPageSegMode(tesseract::PSM_AUTO);
        engine.api->SetVariable("preserve_interword_spaces", "1");
        // OCR is background work: one recognition at a time, one CPU core,
        // so typing, scrolling and PDF drag stay on the other cores.
        engine.api->SetVariable("tessedit_parallelize", "0");
        engine.dataDir = dataDir;
        engine.lang = lang;
    }
    tesseract::TessBaseAPI *api = engine.api.get();
#ifdef MYELIN_OCR_SINGLE_THREAD
    omp_set_num_threads(1);
#endif
    api->SetImage(flattened.constBits(), flattened.width(), flattened.height(), 1,
                  flattened.bytesPerLine());
    api->SetSourceResolution(kRenderDpi);
    struct CancelContext
    {
        std::function<bool()> cancelled;
    } cancelContext{std::move(cancelled)};
    auto cancelCallback = [](void *ctx, int) -> bool {
        auto *context = static_cast<CancelContext *>(ctx);
        return context && context->cancelled && context->cancelled();
    };
    tesseract::ETEXT_DESC monitor;
    if (cancelContext.cancelled) {
        monitor.cancel = cancelCallback;
        monitor.cancel_this = &cancelContext;
    }
    if (api->Recognize(&monitor) != 0) return result;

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
    return true;
}

void OcrCache::closeLocked() const
{
    if (!m_db) return;
    sqlite3_wal_checkpoint_v2(m_db, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
    sqlite3_close(m_db);
    m_db = nullptr;
}

bool OcrCache::page(const QByteArray &docSha, int pageNumber, OcrPage *out) const
{
    if (!out || docSha.size() != 32 || pageNumber < 0) return false;
    const QString currentRecipe = Ocr::recipe();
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
                OcrPage result = OcrPage::fromJson(json.object());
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

bool OcrCache::checked(const QByteArray &docSha, int pageNumber) const
{
    if (docSha.size() != 32 || pageNumber < 0) return false;
    const QString currentRecipe = Ocr::recipe();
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

bool OcrCache::storeSkipped(const QByteArray &docSha, int pageNumber)
{
    if (docSha.size() != 32 || pageNumber < 0) return false;
    QMutexLocker lock(m_mutex);
    if (!openLocked()) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR REPLACE INTO ocr_pages(doc_sha, page, recipe, data) VALUES (?1, ?2, ?3, ?4)",
        -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, pageNumber);
    appendUtf8(stmt, 3, Ocr::recipe().toUtf8());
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
    const QString currentRecipe = Ocr::recipe();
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
    // Quick low-resolution pre-flight: do not render a full 300-dpi page for
    // a noise/photo page that is not document-like. This also keeps the
    // background worker from holding the QtPdf lock longer than necessary.
    const QImage preview = Ocr::renderPdfPage(document, pageNumber, 48);
    if (preview.isNull() || !Ocr::looksLikeDocument(preview)) {
        storeSkipped(docSha, pageNumber);
        if (error) *error = QStringLiteral("Page is not a text-like scan.");
        return {};
    }
    const QImage image = Ocr::renderPdfPage(document, pageNumber);
    if (image.isNull()) {
        if (error) *error = QStringLiteral("Could not render the page for OCR.");
        return {};
    }
    OcrPage result = Ocr::recognize(image, pageSize, pageNumber);
    if (!result.valid()) {
        storeSkipped(docSha, pageNumber);
        if (error) *error = QStringLiteral("OCR found no text on the page.");
        return {};
    }
    QString storeError;
    if (!storePage(docSha, result, &storeError)) {
        if (error) *error = storeError;
    }
    return result;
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
    OcrPage result = Ocr::recognize(image, QSizeF(image.width(), image.height()), 0);
    if (!result.valid()) {
        storeSkipped(docSha, 0);
        if (error) *error = QStringLiteral("OCR found no text in the image.");
        return {};
    }
    QString storeError;
    if (!storePage(docSha, result, &storeError)) {
        if (error) *error = storeError;
    }
    return result;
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
        "DELETE FROM ocr_docs WHERE doc_sha NOT IN (SELECT sha FROM keep_ocr_docs);"
        "COMMIT; DELETE FROM keep_ocr_docs;", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
    if (ok && removed) *removed = sqlite3_total_changes(m_db) - before;
    return ok;
}
