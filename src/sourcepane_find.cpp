#include "sourcepane.h"
#include "sourcedock.h"

#include <QApplication>
#include <QClipboard>
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageNavigator>
#include <QPdfPageRenderer>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>

#include "anchor.h"
#include "imageview.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "ocr.h"
#include "theme.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QPlainTextEdit>

#include <atomic>
#include <cstdio>
#include <memory>
#include <QThread>
#include <QTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeView>
#include <QUuid>

#include <limits>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

#include "sourcepane_p.h"

using namespace SourcePaneDetail;

class SourcePane::FindWorker : public QObject
{
    Q_OBJECT
public:
    explicit FindWorker(std::shared_ptr<std::atomic<quint64>> latest)
        : m_latest(std::move(latest))
    {
    }
    void scan(quint64 serial, const QString &path, const QString &query)
    {
        m_reported = 0;
        if (m_latest->load() != serial) return;
        if (path != m_path) {
            m_path = path;
            m_sha = AnchorResolver::fileSha256(path);
            m_texts.clear();
            m_ocrTexts.clear();
            m_document.reset(new QPdfDocument);
            m_document->load(path);
            m_texts = QVector<QString>(qMax(0, m_document->pageCount()));
            m_ocrTexts = QVector<QString>(m_texts.size());
        }
        const QString recipe = Ocr::recipe();
        const bool hasOcr = OcrCache::instance().hasOcrPages(m_sha, recipe);
        QVector<int> batch;
        QElapsedTimer sent;
        sent.start();
        for (int page = 0; page < m_texts.size(); ++page) {
            if (m_latest->load() != serial) return; // a newer query took over
            QString native = m_texts.at(page);
            if (native.isNull()) {
                native = m_document->getAllText(page).text();
                if (Ocr::needsOcr(native) && !OcrCache::instance().checked(m_sha, page, recipe)) {
                    // OCR is still running: do not cache an empty page so a
                    // later scan sees the OCR result.
                    m_texts[page] = QString();
                } else {
                    if (native.isNull()) native = QStringLiteral("");
                    m_texts[page] = native;
                }
                // QtPdf serialises all its documents on one lock: step aside
                // between pages so the GUI (rendering, the first match's
                // geometry) is never starved by back-to-back page reads.
                QThread::usleep(500);
            }
            QString ocrText = m_ocrTexts.at(page);
            if (hasOcr && ocrText.isNull()) {
                OcrPage ocr;
                if (OcrCache::instance().page(m_sha, page, &ocr, recipe) && ocr.valid()) {
                    ocrText = ocr.text;
                    m_ocrTexts[page] = ocrText;
                } else if (OcrCache::instance().checked(m_sha, page, recipe)) {
                    ocrText = QStringLiteral("");
                    m_ocrTexts[page] = ocrText;
                }
            }
            const auto appendHits = [&](const QString &text, bool derived) {
                if (text.isEmpty()) return;
                for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive);
                     at >= 0 && batch.size() < 16000;
                     at = text.indexOf(query, at + query.size(), Qt::CaseInsensitive)) {
                    batch << page << int(at) << int(query.size()) << (derived ? 1 : 0);
                }
            };
            appendHits(native, false);
            appendHits(ocrText, true);
            // Report early and then every ~50 ms: the first match shows at
            // once, the count grows as the scan goes.
            if (!batch.isEmpty() && (sent.elapsed() > 50 || m_reported == 0)) {
                emit hits(serial, batch, false);
                m_reported += batch.size() / 4;
                batch.clear();
                sent.restart();
            }
        }
        emit hits(serial, batch, true);
        m_reported = 0;
    }

    void scanImage(quint64 serial, const QString &path, const QString &query)
    {
        if (m_latest->load() != serial || query.isEmpty()) return;
        if (path != m_path) {
            m_path = path;
            m_sha = AnchorResolver::fileSha256(path);
            m_document.reset();
            m_texts.clear();
        }
        OcrPage ocr;
        const bool have = OcrCache::instance().page(m_sha, 0, &ocr, Ocr::recipe()) && ocr.valid();
        scanText(serial, have ? ocr.text : QString(), query, true);
    }

    void scanText(quint64 serial, const QString &text, const QString &query,
                  bool derived = false)
    {
        if (m_latest->load() != serial || query.isEmpty()) return;
        QVector<int> batch;
        QElapsedTimer sent;
        sent.start();
        int reported = 0;
        int matched = 0;
        const qsizetype step = qMax<qsizetype>(1, query.size());
        for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive);
             at >= 0 && matched < 5000;
             at = text.indexOf(query, at + step, Qt::CaseInsensitive)) {
            if (m_latest->load() != serial) return;
            batch << 0 << int(at) << int(query.size()) << (derived ? 1 : 0);
            ++matched;
            // First match immediately, then progress batches every ~50 ms.
            if (reported == 0 || batch.size() >= 16000 || sent.elapsed() > 50) {
                emit hits(serial, batch, false);
                reported += batch.size() / 4;
                batch.clear();
                sent.restart();
            }
        }
        emit hits(serial, batch, true);
    }
signals:
    void hits(quint64 serial, const QVector<int> &triples, bool done);

private:
    std::shared_ptr<std::atomic<quint64>> m_latest;
    QString m_path;
    QByteArray m_sha;
    std::unique_ptr<QPdfDocument> m_document;
    QVector<QString> m_texts;
    QVector<QString> m_ocrTexts;
    qsizetype m_reported = 0;
};

QWidget *SourcePane::findHost() const
{
    return m_stack;
}

QString SourcePane::selectedTextForFind() const
{
    if (m_liquidMode && m_stack->currentWidget() == m_liquidView) return m_liquidView->selectedText();
    if (m_stack->currentWidget() == m_pdfView) return m_pdfView->selectedText();
    if (m_stack->currentWidget() == m_plainView) return m_plainView->textCursor().selectedText();
    if (m_stack->currentWidget() == mTextView) return mTextView->textCursor().selectedText();
    return {};
}

void SourcePane::clearFind()
{
    if (m_findLatest) m_findLatest->store(++m_findSerial); // cancels a running scan
    const bool had = !m_findQuery.isEmpty();
    m_findQuery.clear();
    m_findHits.clear();
    m_findIndex = -1;
    m_findStartOffset = 0;
    m_findTextMode = false;
    m_findPath.clear();
    m_findSearching = false;
    m_liquidView->clearFind();
    if (m_imageView) m_imageView->clearHighlights();
    if (had) clearParagraphHighlight();
}

void SourcePane::find(const QString &query, int direction)
{
    if (query.isEmpty() || m_index < 0) {
        clearFind();
        emit findCount(-1, query.isEmpty() ? -1 : 0, false);
        return;
    }
    // Liquid: the reflowed blocks are in memory.
    if (m_liquidMode && m_stack->currentWidget() == m_liquidView) {
        m_findQuery = query;
        const QPair<int, int> r = m_liquidView->findStep(query, direction);
        emit findCount(r.first, r.second, false);
        return;
    }
    const QWidget *shown = m_stack->currentWidget();
    if (m_imageShown) {
        const bool rescan = query != m_findQuery || direction == 0 || m_findSerial == 0
            || m_findTextMode || m_loadedPath != m_findPath;
        if (rescan) {
            m_findQuery = query;
            m_findHits.clear();
            m_findIndex = -1;
            m_findSearching = true;
            m_findTextMode = false;
            m_findPath = m_loadedPath;
            if (!m_findThread) {
                m_findThread = new QThread(this);
                m_findWorker = new FindWorker(m_findLatest);
                m_findWorker->moveToThread(m_findThread);
                connect(m_findThread, &QThread::finished, m_findWorker, &QObject::deleteLater);
                connect(m_findWorker, &FindWorker::hits, this, &SourcePane::onFindHits);
                m_findThread->start();
            }
            const quint64 serial = ++m_findSerial;
            m_findLatest->store(serial);
            const QString path = m_loadedPath;
            QMetaObject::invokeMethod(m_findWorker, [worker = m_findWorker, serial, path, query] {
                worker->scanImage(serial, path, query);
            }, Qt::QueuedConnection);
            emit findCount(-1, 0, true);
            return;
        }
        if (m_findHits.isEmpty()) return;
        const int n = int(m_findHits.size());
        m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : 1)) % n;
        showFindHit();
        emit findCount(m_findIndex, n, m_findSearching);
        return;
    }
    const bool isText = shown == m_plainView || shown == mTextView;
    if (isText) {
        // Text sources: scan the exact displayed text on the find worker. A
        // QTextDocument find loop over a whole book runs on the GUI thread;
        // off it, typing never waits and the hit offsets map 1:1 to cursors.
        const bool rescan = query != m_findQuery || direction == 0 || m_findSerial == 0
            || !m_findTextMode || m_loadedPath != m_findPath;
        if (rescan) {
            m_findQuery = query;
            m_findHits.clear();
            m_findIndex = -1;
            m_findSearching = true;
            m_findTextMode = true;
            m_findPath = m_loadedPath;
            const QTextCursor current = shown == m_plainView
                ? m_plainView->textCursor() : mTextView->textCursor();
            m_findStartOffset = current.selectionStart();
            if (!m_findThread) {
                m_findThread = new QThread(this);
                m_findWorker = new FindWorker(m_findLatest);
                m_findWorker->moveToThread(m_findThread);
                connect(m_findThread, &QThread::finished, m_findWorker, &QObject::deleteLater);
                connect(m_findWorker, &FindWorker::hits, this, &SourcePane::onFindHits);
                m_findThread->start();
            }
            const quint64 serial = ++m_findSerial;
            m_findLatest->store(serial);
            const QString text = loadedText();
            QMetaObject::invokeMethod(m_findWorker, [worker = m_findWorker, serial, text, query] {
                worker->scanText(serial, text, query);
            }, Qt::QueuedConnection);
            emit findCount(-1, 0, true);
            return;
        }
        if (m_findHits.isEmpty()) return;
        const int n = int(m_findHits.size());
        m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : 1)) % n;
        showFindHit();
        emit findCount(m_findIndex, n, m_findSearching);
        return;
    }
    if (!m_pdfDocument) {
        emit findCount(-1, 0, false);
        return;
    }
    // PDF: pages are read and searched on the find thread (its own
    // QPdfDocument, page text cached per document); hits come back in page
    // order. A newer query cancels an older scan between pages.
    const bool rescan = query != m_findQuery || direction == 0 || m_findSerial == 0
        || m_findTextMode || m_loadedPath != m_findPath;
    if (rescan) {
        m_findQuery = query;
        m_findHits.clear();
        m_findIndex = -1;
        m_findSearching = true;
        m_findTextMode = false;
        m_findPath = m_loadedPath;
        const QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
        m_findStartPage = navigator ? navigator->currentPage() : 0;
        if (!m_findThread) {
            m_findThread = new QThread(this);
            m_findWorker = new FindWorker(m_findLatest);
            m_findWorker->moveToThread(m_findThread);
            connect(m_findThread, &QThread::finished, m_findWorker, &QObject::deleteLater);
            connect(m_findWorker, &FindWorker::hits, this, &SourcePane::onFindHits);
            m_findThread->start();
        }
        const quint64 serial = ++m_findSerial;
        m_findLatest->store(serial);
        const QString path = m_loadedPath;
        QMetaObject::invokeMethod(m_findWorker, [worker = m_findWorker, serial, path, query] {
            worker->scan(serial, path, query);
        }, Qt::QueuedConnection);
        emit findCount(-1, 0, true);
        return;
    }
    if (m_findHits.isEmpty()) return;
    const int n = int(m_findHits.size());
    m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : 1)) % n;
    showFindHit();
    emit findCount(m_findIndex, n, m_findSearching);
}

void SourcePane::onFindHits(quint64 serial, const QVector<int> &triples, bool done)
{
    if (serial != m_findSerial || m_findQuery.isEmpty()) return; // stale scan
    if (m_findPath != m_loadedPath) return; // source changed under the scan
    for (int k = 0; k + 3 < triples.size(); k += 4) {
        m_findHits.append({triples.at(k), triples.at(k + 1), triples.at(k + 2),
                           triples.at(k + 3) != 0});
    }
    m_findSearching = !done;
    if (m_findIndex < 0 && !m_findHits.isEmpty()) {
        // First match on or after the page/cursor being read, else wrap.
        for (int k = 0; k < m_findHits.size(); ++k) {
            const bool after = m_findTextMode
                ? m_findHits.at(k).start >= m_findStartOffset
                : m_findHits.at(k).page >= m_findStartPage;
            if (after) {
                m_findIndex = k;
                break;
            }
        }
        if (m_findIndex < 0 && done) m_findIndex = 0;
        if (m_findIndex >= 0) showFindHit();
    }
    emit findCount(m_findIndex, int(m_findHits.size()), !done);
}

void SourcePane::showFindHit()
{
    if (m_findIndex < 0 || m_findIndex >= m_findHits.size()) return;
    const FindHit &hit = m_findHits.at(m_findIndex);
    if (m_findTextMode) {
        const bool plain = m_stack->currentWidget() == m_plainView;
        QTextDocument *doc = plain ? m_plainView->document() : mTextView->document();
        const int last = qMax(0, doc->characterCount() - 1);
        const int start = qBound(0, hit.start, last);
        const int end = qBound(start, hit.start + hit.length, last);
        QTextCursor cursor(doc);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        if (plain) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
        return;
    }
    QColor color = Theme::Warning;
    color.setAlpha(150);
    if (m_imageShown || hit.ocr) {
        if (applyOcrHighlights(hit.page, hit.start, hit.length, color, true)) {
            if (m_imageShown) return;
            if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
                const OcrPage ocr = ocrPageFor(m_paths.at(m_index), hit.page);
                const QVector<QRectF> boxes = ocr.boxesForRange(hit.start, hit.start + hit.length);
                const QPointF location = boxes.isEmpty()
                    ? QPointF() : QPointF(0, qMax<qreal>(0, boxes.first().top() - 80));
                navigator->jump(hit.page, location);
            }
            return;
        }
        if (m_imageShown) return;
    }
    m_pdfView->setHighlight(hit.page, hit.start, hit.length, color, true);
    m_pdfView->selectSpan(hit.page, hit.start, hit.length);
    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        const auto selection = m_pdfView->selectionAt(hit.page, hit.start, hit.length);
        const QPointF location = !selection || selection->boundingRectangle().isEmpty()
            ? QPointF()
            : selection->boundingRectangle().topLeft() - QPointF(0, 80);
        navigator->jump(hit.page, location);
    }
}

#include "sourcepane_find.moc"
