#include "formulaindex.h"

#include "formulastore.h"
#include "ocr.h"
#include "pdfiumlib.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QSet>
#include <QThread>

#include <atomic>
#include <cstring>

namespace {

// 288 dpi: the scale the recognisers were evaluated at.
constexpr qreal kRenderScale = 4.0;
constexpr int kMaxRenderSide = 4800;
// Scanned images carry no page size: assume 300 dpi for one text line.
constexpr qreal kImageLinePixels = 50.0;

} // namespace

class FormulaIndex::Worker : public QObject
{
public:
    Worker(FormulaIndex *owner, const QString &dbPath) : m_owner(owner), m_store(dbPath) {}

    ~Worker() override { closePdf(); }

    void requestStop()
    {
        m_stop.store(true);
        m_cancel.store(true);
    }

    void setDocument(const QString &path, const QByteArray &sha,
                     const QHash<int, QVector<QRectF>> &blocks, quint64 generation)
    {
        if (generation != m_generation.load()) return; // superseded already
        closePdf();
        m_documentGeneration = generation;
        m_path = path;
        m_sha = sha;
        m_blocks = blocks;
        m_pending.clear();
        m_focus.clear();
        m_done = 0;
        m_total = int(blocks.size());
        m_isImage = Ocr::isImagePath(path);
        if (m_sha.isEmpty() || blocks.isEmpty()) return;
        if (!openStore()) return;
        const QString recipe = FormulaModels::recipe();
        m_store.pruneRecipes(m_sha, recipe);
        const QSet<int> done = m_store.donePages(m_sha, recipe);
        QList<int> pages = blocks.keys();
        std::sort(pages.begin(), pages.end());
        for (const int page : pages) {
            if (done.contains(page)) {
                ++m_done;
                emitPage(m_sha, page, m_store.page(m_sha, page, recipe));
            } else {
                m_pending.insert(page);
            }
        }
        emitProgress();
        if (m_pending.isEmpty()) emitFinished();
        schedule();
    }

    void setVisible(const QByteArray &sha, const QVector<int> &pages)
    {
        if (sha != m_sha) return;
        m_focus = pages;
        schedule();
    }

    void schedule()
    {
        if (m_busy || m_stop.load() || m_pending.isEmpty() || m_failed) return;
        m_busy = true;
        QMetaObject::invokeMethod(this, [this] { runOne(); }, Qt::QueuedConnection);
    }

    bool idle() const { return m_pending.isEmpty() || m_failed; }

    std::atomic<quint64> m_generation{0};

private:
    bool openStore()
    {
        if (m_storeOpen) return true;
        QString error;
        m_storeOpen = m_store.open(&error);
        if (!m_storeOpen) emitUnavailable(QStringLiteral("formula store: ") + error);
        return m_storeOpen;
    }

    int nextPage() const
    {
        // Visible pages, then the pages after the view (reading on), then
        // the ones before it, then the rest in order.
        for (const int page : m_focus) {
            if (m_pending.contains(page)) return page;
        }
        if (!m_focus.isEmpty()) {
            const int last = *std::max_element(m_focus.begin(), m_focus.end());
            const int first = *std::min_element(m_focus.begin(), m_focus.end());
            int best = -1;
            for (const int page : m_pending) {
                if (page > last && (best < 0 || page < best)) best = page;
            }
            if (best >= 0 && best - last <= 3) return best;
            int before = -1;
            for (const int page : m_pending) {
                if (page < first && page > before) before = page;
            }
            if (before >= 0 && first - before <= 2) return before;
            if (best >= 0) return best;
        }
        int lowest = -1;
        for (const int page : m_pending) {
            if (lowest < 0 || page < lowest) lowest = page;
        }
        return lowest;
    }

    void closePdf()
    {
        if (!m_document) return;
        if (const Pdfium::Api *pdf = Pdfium::api()) {
            QMutexLocker lock(&Pdfium::mutex());
            pdf->CloseDocument(static_cast<FPDF_DOCUMENT>(m_document));
        }
        m_document = nullptr;
    }

    // Grayscale render of the page; `scale` pixels per page unit.
    QImage renderPage(int page, qreal *scale, qreal *lineCap)
    {
        if (m_isImage) {
            QImage image = Ocr::loadImage(m_path);
            *scale = 1.0;
            *lineCap = kImageLinePixels;
            return image.convertToFormat(QImage::Format_Grayscale8);
        }
        const Pdfium::Api *pdf = Pdfium::api();
        if (!pdf) return {};
        QMutexLocker lock(&Pdfium::mutex());
        if (!m_document) {
            m_document = pdf->LoadDocument(QFile::encodeName(m_path).constData(), nullptr);
            if (!m_document) return {};
        }
        FPDF_PAGE pdfPage = pdf->LoadPage(static_cast<FPDF_DOCUMENT>(m_document), page);
        if (!pdfPage) return {};
        const qreal widthPt = pdf->GetPageWidthF(pdfPage);
        const qreal heightPt = pdf->GetPageHeightF(pdfPage);
        qreal s = kRenderScale;
        if (qMax(widthPt, heightPt) * s > kMaxRenderSide) s = kMaxRenderSide / qMax(widthPt, heightPt);
        const int w = qMax(1, qRound(widthPt * s));
        const int h = qMax(1, qRound(heightPt * s));
        QImage gray;
        FPDF_BITMAP bitmap = pdf->BitmapCreate(w, h, 0);
        if (bitmap) {
            pdf->BitmapFillRect(bitmap, 0, 0, w, h, 0xFFFFFFFFu);
            pdf->RenderPageBitmap(bitmap, pdfPage, 0, 0, w, h, 0, 0);
            const int stride = pdf->BitmapGetStride(bitmap);
            const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bitmap));
            if (src && stride >= w * 4) {
                QImage rgb(w, h, QImage::Format_RGB32);
                for (int y = 0; y < h; ++y) {
                    std::memcpy(rgb.scanLine(y), src + qsizetype(y) * stride, size_t(w) * 4);
                }
                gray = rgb.convertToFormat(QImage::Format_Grayscale8);
            }
            pdf->BitmapDestroy(bitmap);
        }
        pdf->ClosePage(pdfPage);
        *scale = s;
        *lineCap = 12.0;
        return gray;
    }

    void runOne()
    {
        m_busy = false;
        if (m_stop.load() || m_pending.isEmpty() || m_failed) return;
        if (!m_engine.ready()) {
            QString error;
            if (!m_engine.init(&error, &m_stop)) {
                if (m_stop.load()) return;
                m_failed = true;
                emitUnavailable(error);
                return;
            }
        }
        const int page = nextPage();
        if (page < 0) return;
        // A new document (generation) or shutdown (m_stop) raises m_cancel;
        // the page is abandoned and redone when its document comes back.
        // Both are set before m_cancel, so checking them after the reset
        // catches a cancel the reset wiped; later ones stay set.
        m_cancel.store(false);
        const quint64 generation = m_documentGeneration;
        if (m_stop.load() || m_generation.load() != generation) return;
        const QByteArray sha = m_sha;
        qreal scale = 1, lineCap = 12;
        const QImage gray = renderPage(page, &scale, &lineCap);
        QVector<FormulaRecord> records;
        QString error;
        bool ok = !gray.isNull() && !m_cancel.load();
        if (ok) {
            // First-pass readings show at once; the stored page comes after
            // the second reader.
            ok = m_engine.processPage(gray, scale, lineCap, page, m_blocks.value(page), &records,
                                      &m_cancel, &error,
                                      [this, sha, page](const QVector<FormulaRecord> &first) {
                                          emitPage(sha, page, first);
                                      });
        }
        if (m_stop.load() || m_generation.load() != generation || sha != m_sha) {
            return; // superseded: the new document schedules itself
        }
        m_pending.remove(page);
        if (ok) {
            m_store.storePage(sha, page, FormulaModels::recipe(), records);
            ++m_done;
            emitPage(sha, page, records);
        } else if (!error.isEmpty()) {
            qWarning("formula page %d failed: %s", page, qPrintable(error));
        }
        emitProgress();
        if (m_pending.isEmpty()) emitFinished();
        schedule();
    }

    void emitPage(const QByteArray &sha, int page, const QVector<FormulaRecord> &records)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, sha, page, records] {
            emit owner->pageReady(sha, page, records);
        }, Qt::QueuedConnection);
    }
    void emitProgress()
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path = m_path, done = m_done, total = m_total] {
            emit owner->progress(path, done, total);
        }, Qt::QueuedConnection);
    }
    void emitFinished()
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path = m_path, sha = m_sha] {
            emit owner->finished(path, sha);
        }, Qt::QueuedConnection);
    }
    void emitUnavailable(const QString &reason)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, reason] {
            emit owner->unavailable(reason);
        }, Qt::QueuedConnection);
    }

    FormulaIndex *m_owner = nullptr;
    FormulaStore m_store;
    bool m_storeOpen = false;
    FormulaEngine m_engine;
    QString m_path;
    QByteArray m_sha;
    quint64 m_documentGeneration = 0; // generation m_path/m_sha/m_blocks belong to
    QHash<int, QVector<QRectF>> m_blocks;
    QSet<int> m_pending;
    QVector<int> m_focus;
    int m_done = 0;
    int m_total = 0;
    bool m_isImage = false;
    bool m_busy = false;
    bool m_failed = false;
    void *m_document = nullptr;
    std::atomic<bool> m_stop{false};
public:
    std::atomic<bool> m_cancel{false};
};

FormulaIndex::FormulaIndex(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_thread(new QThread(this))
    , m_worker(new Worker(this, databasePath))
{
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("formula-index"));
    m_thread->start(QThread::LowPriority);
}

FormulaIndex::~FormulaIndex()
{
    m_worker->requestStop();
    m_thread->requestInterruption();
    m_thread->quit();
    m_thread->wait();
}

bool FormulaIndex::modelsInstalled(QString *error)
{
    return FormulaModels::locate(nullptr, error);
}

void FormulaIndex::setDocument(const QString &path, const QByteArray &docSha,
                               const QHash<int, QVector<QRectF>> &formulaBlocks)
{
    const quint64 generation = ++m_worker->m_generation;
    m_worker->m_cancel.store(true);
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, path, docSha, formulaBlocks, generation] {
        worker->setDocument(path, docSha, formulaBlocks, generation);
    }, Qt::QueuedConnection);
}

void FormulaIndex::clearDocument()
{
    setDocument(QString(), QByteArray(), {});
}

void FormulaIndex::setVisiblePages(const QByteArray &docSha, const QVector<int> &pages)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, docSha, pages] {
        worker->setVisible(docSha, pages);
    }, Qt::QueuedConnection);
}

void FormulaIndex::flush()
{
    while (true) {
        bool idle = false;
        QMetaObject::invokeMethod(m_worker, [worker = m_worker, &idle] { idle = worker->idle(); },
                                  Qt::BlockingQueuedConnection);
        if (idle) return;
        QThread::msleep(20);
    }
}
