#include "sourceblock.h"

#include "anchor.h"
#include "sourcemark.h"
#include "formulastore.h"
#include "ocr.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include <atomic>

class SourceBlockIndex::Worker : public QObject
{
public:
    Worker(SourceBlockIndex *owner, const QString &dbPath)
        : m_owner(owner), m_store(dbPath)
    {
    }

    void requestStop() { m_stop.store(true); }

    void open()
    {
        QString error;
        if (!m_store.open(&error)) {
            m_openError = error;
        }
    }

    void request(const QString &path, const QByteArray &docSha, bool force = false)
    {
        if (m_stop) return;
        if (!m_openError.isEmpty()) {
            fail(path, m_openError);
            return;
        }
        if (!force && m_store.isCurrent(docSha)) {
            emitReady(path, docSha, m_store.activeAll(docSha));
            return;
        }
        // New document or a recipe bump: parse once, keep old blocks.
        QString error;
        const auto progress = [this, path](int page, int pages) {
            QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, page, pages] {
                emit owner->progress(path, page, pages);
            }, Qt::QueuedConnection);
        };
        bool ocrPending = false;
        const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
            path, docSha, progress, &error, &ocrPending);
        if (m_stop.load()) return;
        if (blocks.isEmpty()) {
            if (ocrPending) {
                m_store.ingestAll(docSha, {},
                                  {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                   {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion},
                                   {QStringLiteral("ocr"), SourceBlockRules::kOcrRecipeVersion}},
                                  &error, true);
                fail(path, QObject::tr("Waiting for OCR…"));
                return;
            }
            fail(path, error.isEmpty() ? QObject::tr("No reflowable text found.") : error);
            return;
        }
        if (!m_store.ingestAll(docSha, blocks,
                               {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion},
                                {QStringLiteral("ocr"), SourceBlockRules::kOcrRecipeVersion}},
                               &error, ocrPending)) {
            fail(path, error);
            return;
        }
        emitReady(path, docSha, m_store.activeAll(docSha));
    }

    void prune(const QSet<QByteArray> &referenced)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QElapsedTimer timer;
        timer.start();
        QString error;
        const int deleted = m_store.pruneSuperseded(referenced, &error);
        if (deleted > 0) SourceBlockStore::compact(m_store.handle());
        if (deleted < 0) {
            qWarning("source blocks: prune failed: %s", qPrintable(error));
        } else if (deleted > 0) {
            qInfo("source blocks: pruned %d superseded blocks in %lld ms", deleted,
                  static_cast<long long>(timer.elapsed()));
        }
    }

    void pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                              const QVector<QByteArray> &keepDocs,
                              const QString &markDatabasePath)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QSet<QByteArray> keep;
        keep.reserve(liveSourcePaths.size() + keepDocs.size());
        for (const QByteArray &sha : keepDocs) {
            if (sha.size() == 32) keep.insert(sha);
        }
        for (const QString &path : liveSourcePaths) {
            if (m_stop) return;
            if (path.isEmpty() || !QFileInfo::exists(path)) continue;
            const QByteArray sha = AnchorResolver::cachedFileSha256(path);
            if (sha.size() == 32) keep.insert(sha);
        }
        QString error;
        int removedBlocks = 0;
        if (!m_store.pruneDocumentsExcept(keep, &removedBlocks, &error)) {
            qWarning("source blocks: orphan prune failed: %s", qPrintable(error));
        } else if (removedBlocks > 0) {
            SourceBlockStore::compact(m_store.handle());
            qInfo("source blocks: pruned %d orphan blocks", removedBlocks);
        }
        int removedOcr = 0;
        if (OcrCache::instance().pruneDocumentsExcept(keep, &removedOcr) && removedOcr > 0) {
            qInfo("ocr cache: pruned %d orphan rows", removedOcr);
        }
        SourceMarkStore marks(markDatabasePath);
        if (!markDatabasePath.isEmpty() && marks.open(&error)) {
            int removedMarks = 0;
            if (!marks.pruneDocumentsExcept(keep, &removedMarks, &error)) {
                qWarning("source marks: orphan prune failed: %s", qPrintable(error));
            } else if (removedMarks > 0) {
                qInfo("source marks: pruned %d orphan marks", removedMarks);
            }
        }
        // Formula readings (derived) and corrections (user data tied to the
        // deleted source, like its marks; their history stays in history.sqlite).
        if (QFileInfo::exists(FormulaStore::defaultPath())) {
            FormulaStore formulas(FormulaStore::defaultPath());
            int removed = 0;
            if (formulas.open(&error) && formulas.pruneDocumentsExcept(keep, &removed) && removed > 0) {
                qInfo("formula readings: pruned %d orphan sources", removed);
            }
        }
        if (QFileInfo::exists(FormulaCorrectionStore::defaultPath())) {
            FormulaCorrectionStore fixes(FormulaCorrectionStore::defaultPath());
            int removed = 0;
            if (fixes.open(&error) && fixes.pruneDocumentsExcept(keep, &removed) && removed > 0) {
                qInfo("formula corrections: pruned %d orphan sources", removed);
            }
        }
    }

    void assignBlocks(QVector<BlockAssignment> assignments)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QVector<BlockAssignment> assigned;
        for (BlockAssignment &a : assignments) {
            if (m_store.assign(a)) assigned.append(a);
        }
        if (assigned.isEmpty()) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, assigned] {
            emit owner->blocksAssigned(assigned);
        }, Qt::QueuedConnection);
    }

    std::atomic<bool> m_stop{false};

private:
    void emitReady(const QString &path, const QByteArray &docSha,
                   const QVector<SourceBlock> &blocks)
    {
        QMetaObject::invokeMethod(m_owner,
            [owner = m_owner, path, docSha, blocks] {
                emit owner->blocksReady(path, docSha, blocks);
            }, Qt::QueuedConnection);
    }

    void fail(const QString &path, const QString &error)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, error] {
            emit owner->failed(path, error);
        }, Qt::QueuedConnection);
    }

    SourceBlockIndex *m_owner = nullptr;
    SourceBlockStore m_store;
    QString m_openError;
};

SourceBlockIndex::SourceBlockIndex(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_thread(new QThread(this))
    , m_worker(new Worker(this, databasePath))
{
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("source-blocks"));
    m_thread->start(QThread::LowPriority);
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] { worker->open(); },
                              Qt::BlockingQueuedConnection);
}

SourceBlockIndex::~SourceBlockIndex()
{
    // Cooperative shutdown: extraction checks interruption between pages and
    // queued requests check the stop flag, so no QThread::terminate().
    m_worker->requestStop();
    m_thread->requestInterruption();
    m_thread->quit();
    m_thread->wait();
}

void SourceBlockIndex::request(const QString &path, const QByteArray &docSha, bool force)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, path, docSha, force] {
        worker->request(path, docSha, force);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::prune(const QSet<QByteArray> &referencedBlockIds)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, referencedBlockIds] {
        worker->prune(referencedBlockIds);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                                            const QVector<QByteArray> &keepDocs,
                                            const QString &markDatabasePath)
{
    QMetaObject::invokeMethod(m_worker,
        [worker = m_worker, liveSourcePaths, keepDocs, markDatabasePath] {
            worker->pruneOrphanedContent(liveSourcePaths, keepDocs, markDatabasePath);
        }, Qt::QueuedConnection);
}

void SourceBlockIndex::assignBlocks(const QVector<BlockAssignment> &assignments)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, assignments] {
        worker->assignBlocks(assignments);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::flush()
{
    QMetaObject::invokeMethod(m_worker, [] {}, Qt::BlockingQueuedConnection);
}