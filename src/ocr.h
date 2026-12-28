#pragma once

#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QSet>
#include <QSizeF>
#include <QString>
#include <QVector>
#include <functional>
#include <QRectF>

class QPdfDocument;

// The result of running Tesseract on one page/image. Coordinates are page
// points for PDFs (matching QtPdf/pdfium anchors) and image pixels for
// standalone images. OCR text is derived text: it is cached separately from
// the immutable source bytes and never replaces them.
struct OcrWord
{
    QRectF box;
    QString text;
    int start = 0;
    int end = 0;
    int confidence = 0;
};

struct OcrParagraph
{
    QRectF box;
    QString text;
    int start = 0;
    int end = 0;
    QString kind = QStringLiteral("paragraph");
    int confidence = 0;
};

enum class OcrStatus
{
    Failed,          // init/recognition error: never cache
    Cancelled,       // interrupted: never cache
    CompletedEmpty,  // finished and found no text/visuals: cache a checked marker
    Recognized,      // finished with usable text and/or visual regions
};

struct OcrPage
{
    OcrStatus status = OcrStatus::Failed;
    int page = 0;
    QSizeF pageSize;
    QString text;
    QVector<OcrParagraph> paragraphs;
    QVector<OcrWord> words;
    QVector<QRectF> visuals;
    // Text laid over a picture (Ocr::recognizePicture): searchable, but the
    // picture stays the thing to look at.
    bool overlay = false;
    QString recipe;
    QString engine;

    bool valid() const;
    bool completed() const;
    // Boxes of OCR words intersecting [start, end) in this page's text.
    QVector<QRectF> boxesForRange(int start, int end) const;
    QJsonObject toJson() const;
    static OcrPage fromJson(const QJsonObject &json);
};

namespace Ocr {

inline constexpr quint32 kRecipeVersion = 1;
inline constexpr quint32 kPreprocessVersion = 2;
// Version of the picture-lettering pass (OcrOverlay). It only ever adds text
// to images page OCR read nothing in, so a bump keeps every other cached page.
inline constexpr quint32 kOverlayVersion = 1;
// Tables of contents get a second, row-by-row read (OcrLayout::contentsRegions).
// The recipe does not name it: ocr.sqlite schema 2 drops older contents pages, so
// only those are read again.
inline constexpr int kRenderDpi = 300;

QString recipe();
QString engineVersion();
QString tessdataPath();
bool available(QString *error = nullptr);
bool isImagePath(const QString &path);
// PDFs and images: the sources whose indexed text can come from OCR.
bool usesOcr(const QString &path);
// Every page of the source has been looked at under `recipe`.
bool documentChecked(const QString &path, const QByteArray &docSha, const QString &recipe);
// A page whose native text layer is missing/too thin to search or reflow.
bool needsOcr(const QString &nativeText);
QImage loadImage(const QString &path, QSize *pixelSize = nullptr, QString *error = nullptr);
QImage renderPdfPage(QPdfDocument &document, int page, int dpi = kRenderDpi);
OcrPage recognize(const QImage &image, const QSizeF &pageSize, int page,
                  std::function<bool()> cancelled = {});
// For image files: recognize(), and when that finds no text, a second look for
// light or dark lettering laid over the picture.
OcrPage recognizePicture(const QImage &image, const QSizeF &pageSize, int page,
                         std::function<bool()> cancelled = {});

} // namespace Ocr

// Process-wide content-addressed OCR cache (ocr.sqlite), keyed by source
// SHA-256 + page + OCR recipe. SQLite access is guarded so reader threads can
// annotate hits while the worker writes new pages. Tesseract itself is only
// called from worker threads through ensure*().
class OcrCache
{
public:
    static OcrCache &instance();
    ~OcrCache();

    void setDatabasePath(const QString &path);
    // The layout-refined page (OcrLayout::refine of the cached raw page).
    // `recipe`, when supplied, must be the actual current recipe identity
    // computed by Ocr::recipe(); callers that read many pages compute it once.
    bool page(const QByteArray &docSha, int page, OcrPage *out,
              const QString &recipe = {}) const;
    // True when this page+recipe has already been looked at (a successful
    // OCR page, or a page/image that was skipped as non-text/blank).
    bool checked(const QByteArray &docSha, int page, const QString &recipe = {}) const;
    // True when at least one page for this source/revision has recognized OCR
    // content under the current recipe. Used to skip per-page OCR lookups for
    // plain native-text PDFs.
    // Pages looked at under `recipe`, with or without recognized text.
    int checkedPages(const QByteArray &docSha, const QString &recipe) const;
    bool hasOcrPages(const QByteArray &docSha, const QString &recipe = {}) const;
    bool storePage(const QByteArray &docSha, const OcrPage &page, QString *error = nullptr);
    bool storeSkipped(const QByteArray &docSha, int page, const QString &recipe = {});
    OcrPage ensurePdfPage(QPdfDocument &document, const QString &path, const QByteArray &docSha,
                          int page, const QSizeF &pageSize, QString *error = nullptr);
    OcrPage ensureImagePage(const QString &path, const QByteArray &docSha, QString *error = nullptr);
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr);
    bool stats(int *docCount, int *pageCount) const;

private:
    OcrCache();
    bool openLocked(QString *error = nullptr) const;
    void closeLocked() const;
    void migrateLocked() const;
    void migrateOverlayLocked() const;
    void migrateContentsLocked() const;

    mutable class QMutex *m_mutex = nullptr;
    mutable class QMutex *m_recognizeMutex = nullptr;
    QString m_path;
    mutable class sqlite3 *m_db = nullptr;
};
