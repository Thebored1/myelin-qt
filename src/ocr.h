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
inline constexpr int kRenderDpi = 300;

QString recipe();
QString engineVersion();
QString tessdataPath();
bool available(QString *error = nullptr);
bool isImagePath(const QString &path);
// A page whose native text layer is missing/too thin to search or reflow.
bool needsOcr(const QString &nativeText);
QImage loadImage(const QString &path, QSize *pixelSize = nullptr, QString *error = nullptr);
QImage renderPdfPage(QPdfDocument &document, int page, int dpi = kRenderDpi);
OcrPage recognize(const QImage &image, const QSizeF &pageSize, int page,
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
    bool page(const QByteArray &docSha, int page, OcrPage *out) const;
    // True when this page+recipe has already been looked at (a successful
    // OCR page, or a page/image that was skipped as non-text/blank).
    bool checked(const QByteArray &docSha, int page) const;
    bool storePage(const QByteArray &docSha, const OcrPage &page, QString *error = nullptr);
    bool storeSkipped(const QByteArray &docSha, int page);
    OcrPage ensurePdfPage(QPdfDocument &document, const QString &path, const QByteArray &docSha,
                          int page, const QSizeF &pageSize, QString *error = nullptr);
    OcrPage ensureImagePage(const QString &path, const QByteArray &docSha, QString *error = nullptr);
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr);

private:
    OcrCache();
    bool openLocked(QString *error = nullptr) const;
    void closeLocked() const;

    mutable class QMutex *m_mutex = nullptr;
    mutable class QMutex *m_recognizeMutex = nullptr;
    QString m_path;
    mutable class sqlite3 *m_db = nullptr;
};
