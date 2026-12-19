#include "ocrindex.h"

#include "anchor.h"
#include "ocr.h"
#include "pdfiumlib.h"

#include <QFileInfo>
#include <QImage>
#include <QMutexLocker>
#include <QSizeF>
#include <QPdfDocument>
#include <QQueue>
#include <QSet>
#include <QThread>

#include <atomic>
#include <cstring>

class OcrIndex::Worker : public QObject
{
public:
    explicit Worker(OcrIndex *owner) : m_owner(owner) {}

    void requestStop() { m_stop.store(true); }

    void request(const QString &path)
    {
        if (m_stop.load() || path.isEmpty()) return;
        if (m_pending.contains(path)) return;
        m_pending.insert(path);
        m_queue.enqueue(path);
        schedule();
    }

    void flush();
    bool idle() const { return m_queue.isEmpty() && m_running.isEmpty(); }

    void runOne()
    {
        m_busy = false;
        if (m_stop.load()) return;
        if (m_queue.isEmpty()) return;
        const QString path = m_queue.dequeue();
        if (!QFileInfo::exists(path)) {
            m_pending.remove(path);
            schedule();
            return;
        }
        m_busy = true;
        m_running = path;
        const QByteArray sha = AnchorResolver::fileSha256(path);
        const QString suffix = QFileInfo(path).suffix().toLower();
        if (sha.size() != 32) {
            emitFinished(path, sha);
        } else if (suffix == QLatin1String("pdf")) {
            const Pdfium::Api *pdf = Pdfium::api();
            FPDF_DOCUMENT document = nullptr;
            if (pdf) {
                QMutexLocker lock(&Pdfium::mutex());
                document = pdf->LoadDocument(QFile::encodeName(path).constData(), nullptr);
            }
            if (pdf && document) {
                int pages = 0;
                {
                    QMutexLocker lock(&Pdfium::mutex());
                    pages = pdf->GetPageCount(document);
                }
                for (int page = 0; page < pages; ++page) {
                    if (m_stop.load()) break;
                    emitProgress(path, page, pages);
                    if (OcrCache::instance().checked(sha, page)) continue;
                    bool skip = false;
                    QImage preview;
                    QImage full;
                    QSizeF pageSize;
                    {
                        QMutexLocker lock(&Pdfium::mutex());
                        FPDF_PAGE pdfPage = pdf->LoadPage(document, page);
                        if (!pdfPage) continue;
                        FPDF_TEXTPAGE textPage = pdf->TextLoadPage(pdfPage);
                        const int count = textPage ? pdf->TextCountChars(textPage) : 0;
                        QString native;
                        if (count > 0) {
                            QVector<unsigned short> buffer(count + 1, 0);
                            const int written = pdf->TextGetText(textPage, 0, count, buffer.data());
                            native = QString::fromUtf16(
                                reinterpret_cast<const char16_t *>(buffer.constData()),
                                qBound(0, written - 1, count));
                        }
                        if (textPage) pdf->TextClosePage(textPage);
                        if (!Ocr::needsOcr(native)) {
                            pdf->ClosePage(pdfPage);
                            skip = true; // native text: mark checked, never OCR
                        } else {
                        const qreal widthPt = pdf->GetPageWidthF(pdfPage);
                        const qreal heightPt = pdf->GetPageHeightF(pdfPage);
                        pageSize = QSizeF(widthPt, heightPt);
                        auto render = [&](int dpi) -> QImage {
                            if (widthPt <= 0 || heightPt <= 0) return {};
                            const qreal scale = qreal(dpi) / 72.0;
                            int w = qMax(1, qRound(widthPt * scale));
                            int h = qMax(1, qRound(heightPt * scale));
                            const int largest = qMax(w, h);
                            if (largest > 4800) {
                                const qreal shrink = 4800.0 / largest;
                                w = qMax(1, qRound(w * shrink));
                                h = qMax(1, qRound(h * shrink));
                            }
                            FPDF_BITMAP bitmap = pdf->BitmapCreate(w, h, 0);
                            if (!bitmap) return {};
                            pdf->BitmapFillRect(bitmap, 0, 0, w, h, 0xFFFFFFFFu);
                            pdf->RenderPageBitmap(bitmap, pdfPage, 0, 0, w, h, 0, 0);
                            const int stride = pdf->BitmapGetStride(bitmap);
                            const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bitmap));
                            QImage image(w, h, QImage::Format_RGB32);
                            if (src && stride >= w * 4) {
                                for (int y = 0; y < h; ++y) {
                                    std::memcpy(image.scanLine(y), src + qsizetype(y) * stride,
                                                size_t(w) * 4);
                                }
                            }
                            pdf->BitmapDestroy(bitmap);
                            return image;
                        };
                        preview = render(48);
                        if (preview.isNull() || !Ocr::looksLikeDocument(preview)) {
                            skip = true;
                        } else {
                            full = render(Ocr::kRenderDpi);
                        }
                        pdf->ClosePage(pdfPage);
                        }
                    }
                    if (skip) {
                        OcrCache::instance().storeSkipped(sha, page);
                        continue;
                    }
                    if (full.isNull()) continue;
                    const OcrPage result = Ocr::recognize(full, pageSize, page,
                        [this] { return m_stop.load(); });
                    if (result.valid()) {
                        OcrCache::instance().storePage(sha, result);
                        emitPageReady(path, sha, page);
                    } else {
                        OcrCache::instance().storeSkipped(sha, page);
                    }
                }
                {
                    QMutexLocker lock(&Pdfium::mutex());
                    pdf->CloseDocument(document);
                }
            }
            emitFinished(path, sha);
        } else if (Ocr::isImagePath(path)) {
            emitProgress(path, 0, 1);
            if (!OcrCache::instance().checked(sha, 0)) {
                const OcrPage result = OcrCache::instance().ensureImagePage(path, sha);
                if (result.valid()) emitPageReady(path, sha, 0);
            }
            emitFinished(path, sha);
        } else {
            emitFinished(path, sha);
        }
        m_pending.remove(path);
        m_running.clear();
        m_busy = false;
        schedule();
    }

    void schedule()
    {
        if (m_busy || m_stop.load() || m_queue.isEmpty()) return;
        m_busy = true;
        QMetaObject::invokeMethod(this, [this] { runOne(); }, Qt::QueuedConnection);
    }

    QSet<QString> m_pending;
    QQueue<QString> m_queue;
    QString m_running;
    bool m_busy = false;
    std::atomic<bool> m_stop{false};

private:
    void emitProgress(const QString &path, int page, int pages)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, page, pages] {
            emit owner->progress(path, page, pages);
        }, Qt::QueuedConnection);
    }
    void emitPageReady(const QString &path, const QByteArray &sha, int page)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, sha, page] {
            emit owner->pageReady(path, sha, page);
        }, Qt::QueuedConnection);
    }
    void emitFinished(const QString &path, const QByteArray &sha)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, sha] {
            emit owner->finished(path, sha);
        }, Qt::QueuedConnection);
    }
    OcrIndex *m_owner = nullptr;
};

void OcrIndex::Worker::flush() {}

OcrIndex::OcrIndex(QObject *parent)
    : QObject(parent)
    , m_thread(new QThread(this))
    , m_worker(new Worker(this))
{
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("ocr-index"));
    m_thread->start(QThread::LowPriority);
}

OcrIndex::~OcrIndex()
{
    m_worker->requestStop();
    m_thread->requestInterruption();
    m_thread->quit();
    m_thread->wait();
}

void OcrIndex::request(const QString &path)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, path] {
        worker->request(path);
    }, Qt::QueuedConnection);
}

void OcrIndex::flush()
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] {
        // Wait for the current job to yield; queued jobs continue after.
        Q_UNUSED(worker);
    }, Qt::BlockingQueuedConnection);
}
