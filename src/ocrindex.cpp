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

    void emitStats()
    {
        int docs = 0;
        int pages = 0;
        if (m_stop.load() || !OcrCache::instance().stats(&docs, &pages)) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, docs, pages] {
            emit owner->statsReady(docs, pages);
        }, Qt::QueuedConnection);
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
            // Deleted while queued: still report it, or whoever counts
            // outstanding files waits for this one forever.
            m_pending.remove(path);
            emitFinished(path, {}, false);
            schedule();
            return;
        }
        m_busy = true;
        m_running = path;
        bool changed = false;
        const QByteArray sha = AnchorResolver::fileSha256(path);
        const QString suffix = QFileInfo(path).suffix().toLower();
        if (sha.size() != 32) {
            emitFinished(path, sha, changed);
        } else if (suffix == QLatin1String("pdf")) {
            const QString recipe = Ocr::recipe();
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
                    if (OcrCache::instance().checked(sha, page, recipe)) continue;
                    emitProgress(path, page, pages);
                    bool nativePage = false;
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
                        const qreal widthPt = pdf->GetPageWidthF(pdfPage);
                        const qreal heightPt = pdf->GetPageHeightF(pdfPage);
                        const qreal pageArea = widthPt * heightPt;
                        // Mixed scans: a native header/footer/watermark alone
                        // does not make the page searchable. A page with a
                        // large raster image and no body-sized native text
                        // goes through OCR regardless of the header glyphs.
                        double imageArea = 0;
                        const int objects = pdf->PageCountObjects(pdfPage);
                        for (int i = 0; i < objects; ++i) {
                            FPDF_PAGEOBJECT object = pdf->PageGetObject(pdfPage, i);
                            if (!object || pdf->PageObjGetType(object) != FPDF_PAGEOBJ_IMAGE) {
                                continue;
                            }
                            float l = 0, b = 0, r = 0, t = 0;
                            if (!pdf->PageObjGetBounds(object, &l, &b, &r, &t)) continue;
                            const QRectF bounds(qMin(l, r), qMin(b, t), qAbs(r - l), qAbs(t - b));
                            const QRectF clipped = bounds.intersected(QRectF(0, 0, widthPt, heightPt));
                            imageArea += clipped.width() * clipped.height();
                        }
                        const qreal imageCoverage = pageArea > 0
                            ? qMin<qreal>(1.0, imageArea / pageArea) : 0;
                        int alnum = 0;
                        for (const QChar c : native) {
                            if (c.isLetterOrNumber()) ++alnum;
                        }
                        // Only truly empty/near-empty native text or an
                        // image-dominated page (mixed scan) needs OCR. A
                        // sparse but native vector page stays native.
                        const bool need = alnum < 24
                            || (imageCoverage >= 0.30 && alnum < 2500);
                        if (!need) {
                            nativePage = true;
                        } else {
                            pageSize = QSizeF(widthPt, heightPt);
                            if (widthPt > 0 && heightPt > 0) {
                                const qreal scale = qreal(Ocr::kRenderDpi) / 72.0;
                                int w = qMax(1, qRound(widthPt * scale));
                                int h = qMax(1, qRound(heightPt * scale));
                                const int largest = qMax(w, h);
                                if (largest > 4800) {
                                    const qreal shrink = 4800.0 / largest;
                                    w = qMax(1, qRound(w * shrink));
                                    h = qMax(1, qRound(h * shrink));
                                }
                                FPDF_BITMAP bitmap = pdf->BitmapCreate(w, h, 0);
                                if (bitmap) {
                                    pdf->BitmapFillRect(bitmap, 0, 0, w, h, 0xFFFFFFFFu);
                                    pdf->RenderPageBitmap(bitmap, pdfPage, 0, 0, w, h, 0, 0);
                                    const int stride = pdf->BitmapGetStride(bitmap);
                                    const uchar *src = static_cast<const uchar *>(
                                        pdf->BitmapGetBuffer(bitmap));
                                    full = QImage(w, h, QImage::Format_RGB32);
                                    if (src && stride >= w * 4) {
                                        for (int y = 0; y < h; ++y) {
                                            std::memcpy(full.scanLine(y),
                                                        src + qsizetype(y) * stride,
                                                        size_t(w) * 4);
                                        }
                                    }
                                    pdf->BitmapDestroy(bitmap);
                                }
                            }
                        }
                        pdf->ClosePage(pdfPage);
                    }
                    if (nativePage) {
                        changed |= OcrCache::instance().storeSkipped(sha, page, recipe);
                        continue;
                    }
                    if (full.isNull()) continue; // render failed; retry later
                    const OcrPage result = Ocr::recognize(full, pageSize, page,
                        [this] { return m_stop.load(); });
                    if (result.status == OcrStatus::Recognized) {
                        changed |= OcrCache::instance().storePage(sha, result);
                        emitPageReady(path, sha, page);
                    } else if (result.status == OcrStatus::CompletedEmpty) {
                        changed |= OcrCache::instance().storeSkipped(sha, page, recipe);
                    } else if (result.status == OcrStatus::Cancelled) {
                        break; // never cache cancelled work
                    }
                    // Failed recognition writes nothing so a later run retries.
                }
                {
                    QMutexLocker lock(&Pdfium::mutex());
                    pdf->CloseDocument(document);
                }
            }
            emitFinished(path, sha, changed);
        } else if (Ocr::isImagePath(path)) {
            const QString recipe = Ocr::recipe();
            if (!OcrCache::instance().checked(sha, 0, recipe)) {
                emitProgress(path, 0, 1);
                QImage image;
                QString imageError;
                image = Ocr::loadImage(path, nullptr, &imageError);
                if (!image.isNull()) {
                    const OcrPage result = Ocr::recognizePicture(
                        image, QSizeF(image.width(), image.height()), 0,
                        [this] { return m_stop.load(); });
                    if (result.status == OcrStatus::Recognized) {
                        changed |= OcrCache::instance().storePage(sha, result);
                        emitPageReady(path, sha, 0);
                    } else if (result.status == OcrStatus::CompletedEmpty) {
                        changed |= OcrCache::instance().storeSkipped(sha, 0, recipe);
                    }
                    // Cancelled/Failed images write nothing and retry later.
                }
            }
            emitFinished(path, sha, changed);
        } else {
            emitFinished(path, sha, changed);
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
    void emitFinished(const QString &path, const QByteArray &sha, bool changed)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, sha, changed] {
            emit owner->finished(path, sha, changed);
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

void OcrIndex::requestStats()
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] { worker->emitStats(); },
                              Qt::QueuedConnection);
}

void OcrIndex::flush()
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] {
        // Wait for the current job to yield; queued jobs continue after.
        Q_UNUSED(worker);
    }, Qt::BlockingQueuedConnection);
}
