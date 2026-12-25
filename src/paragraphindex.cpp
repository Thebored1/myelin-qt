#include "paragraphindex.h"

#include "anchor.h"
#include "ocr.h"
#include "paragraphrank.h"
#include "paragraphsplit.h"
#include "sourceblock.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPdfDocument>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QQueue>
#include <QStandardPaths>
#include <QHostAddress>
#include <QTcpServer>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <sqlite3.h>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <memory>
#include <atomic>
#include <cmath>

namespace {

constexpr int kEmbedBatch = 16;
constexpr int kServerLogLimit = 20000;

// One vector per content-addressed block, keyed by block_id alone: the ID
// already hashes the recipe, its version, the document, page, box and text,
// so the same paragraph in two notes' copies of a paper is embedded once,
// and a parser upgrade adds new vectors without touching old ones. Sources
// map notes to documents; search joins them against the document's active
// blocks only.
const char *kSchema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA temp_store = MEMORY;
PRAGMA mmap_size = 67108864;
PRAGMA cache_size = -16384;
DROP TABLE IF EXISTS paragraphs;
DROP TABLE IF EXISTS paragraph_files;
CREATE TABLE IF NOT EXISTS block_vectors(
    block_id BLOB PRIMARY KEY, model_sha TEXT NOT NULL, vector BLOB NOT NULL);
CREATE TABLE IF NOT EXISTS indexed_sources(
    note_id TEXT NOT NULL, path TEXT NOT NULL, doc_sha BLOB NOT NULL,
    size INTEGER NOT NULL, mtime INTEGER NOT NULL, model_sha TEXT NOT NULL,
    text_recipe INTEGER NOT NULL, block_count INTEGER NOT NULL, ocr_recipe INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY(note_id, path));
)SQL";

// Blocks worth a vector: real paragraphs, not page furniture or labels.
bool embeddable(const SourceBlock &block)
{
    return SourceBlockRules::isTextRecipe(block.recipe)
        && block.kind != QLatin1String("margin")
        && ParagraphSplit::normalizeForEmbedding(block.text).size() >= 40;
}

sqlite3 *openDb(const QString &path)
{
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 2000);
    sqlite3_exec(db, kSchema, nullptr, nullptr, nullptr);
    sqlite3_exec(db, "ALTER TABLE indexed_sources ADD COLUMN ocr_recipe INTEGER NOT NULL DEFAULT 0",
                 nullptr, nullptr, nullptr);
    // The OCR recipe a PDF/image was indexed with ('' = before this column).
    sqlite3_exec(db, "ALTER TABLE indexed_sources ADD COLUMN ocr_data TEXT NOT NULL DEFAULT ''",
                 nullptr, nullptr, nullptr);
    return db;
}

sqlite3_stmt *prepare(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v3(db, sql, -1, SQLITE_PREPARE_PERSISTENT, &stmt, nullptr);
    return stmt;
}

void bindText(sqlite3_stmt *stmt, int index, const QString &value)
{
    const QByteArray utf8 = value.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

QString columnText(sqlite3_stmt *stmt, int index)
{
    return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, index)),
                             sqlite3_column_bytes(stmt, index));
}

void run(sqlite3_stmt *stmt)
{
    sqlite3_step(stmt);
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
}

int freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 12330;
    }
    const int port = probe.serverPort();
    probe.close();
    return port;
}

} // namespace

class ParagraphIndex::Worker : public QObject
{
public:
    Worker(ParagraphIndex *owner, const QString &databasePath, bool useGpu)
        : m_owner(owner)
        , m_dbPath(databasePath)
        , m_manifest(ModelManifest::load())
        , m_useGpu(useGpu)
    {
    }

    ~Worker() override
    {
        stopServer();
        for (sqlite3_stmt *stmt : {m_fileState, m_insertVector, m_hasVector,
                                   m_upsertFile, m_deleteFile, m_count, m_deleteNoteFiles}) {
            if (stmt) sqlite3_finalize(stmt);
        }
        if (m_db) sqlite3_close(m_db);
    }

    void open()
    {
        m_db = openDb(m_dbPath);
        if (!m_db) {
            publish(ParagraphStatus::Error,
                    tr("Could not open the paragraph index (%1).").arg(m_dbPath));
            return;
        }
        // Vectors from another model can never be compared with this one's.
        {
            sqlite3_stmt *prune = prepare(m_db, "DELETE FROM block_vectors WHERE model_sha != ?1");
            bindText(prune, 1, m_manifest.sha256);
            sqlite3_step(prune);
            sqlite3_finalize(prune);
        }
        m_fileState = prepare(m_db,
            "SELECT size, mtime, model_sha, text_recipe, ocr_recipe, ocr_data FROM indexed_sources "
            "WHERE note_id = ?1 AND path = ?2");
        m_insertVector = prepare(m_db,
            "INSERT OR REPLACE INTO block_vectors(block_id, model_sha, vector) VALUES (?1, ?2, ?3)");
        m_hasVector = prepare(m_db,
            "SELECT 1 FROM block_vectors WHERE block_id = ?1 AND model_sha = ?2");
        m_upsertFile = prepare(m_db,
            "INSERT OR REPLACE INTO indexed_sources(note_id, path, doc_sha, size, mtime, model_sha, "
            "text_recipe, block_count, ocr_recipe, ocr_data) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)");
        m_deleteFile = prepare(m_db,
            "DELETE FROM indexed_sources WHERE note_id = ?1 AND path = ?2");
        m_count = prepare(m_db, "SELECT COALESCE(SUM(block_count), 0) FROM indexed_sources");
        m_deleteNoteFiles = prepare(m_db, "DELETE FROM indexed_sources WHERE note_id = ?1");
        m_blocks = std::make_unique<SourceBlockStore>(
            QFileInfo(m_dbPath).dir().filePath(QStringLiteral("sourceblocks.sqlite")));
        QString blockError;
        if (!m_blocks->open(&blockError)) m_blocks.reset();
    }

    void requestStop() { m_stop.store(true); }
    bool idle() const { return !m_processing && !m_haveCurrent && m_jobs.isEmpty(); }

    void setUseGpu(bool useGpu)
    {
        if (m_useGpu == useGpu) {
            return;
        }
        m_useGpu = useGpu;
        stopServer();
        m_lastError.clear();
        m_retryAt = QDateTime();
        const int rows = countRows();
        publish(ParagraphStatus::Ready,
                useGpu ? tr("Paragraph model set to GPU; it will restart on the next search.")
                       : tr("Paragraph model set to CPU; it will restart on the next search."),
                rows, rows);
    }

    void indexSource(const QString &noteId, const QString &path, bool force)
    {
        if (m_stop) return;
        m_cancelled.remove(noteId + QLatin1Char('\n') + path);
        m_cancelledNotes.remove(noteId);
        Job job;
        job.noteId = noteId;
        job.path = path;
        job.force = force;
        m_jobs.enqueue(job);
        schedule();
    }

    void removeSource(const QString &noteId, const QString &path)
    {
        m_cancelled.insert(noteId + QLatin1Char('\n') + path);
        if (!m_db) return;
        bindText(m_deleteFile, 1, noteId);
        bindText(m_deleteFile, 2, path);
        run(m_deleteFile);
        m_cacheDirty = true;
    }

    void removeNote(const QString &noteId)
    {
        m_cancelledNotes.insert(noteId);
        if (!m_db) return;
        bindText(m_deleteNoteFiles, 1, noteId);
        run(m_deleteNoteFiles);
        m_cacheDirty = true;
    }

    QVector<ParagraphHit> searchBlocking(const QString &query, int limit, QString *error,
                                         const QString &noteFilter = {})
    {
        QVector<ParagraphHit> hits;
        if (query.trimmed().isEmpty()) {
            return hits;
        }
        if (m_stop.load()) {
            if (error) *error = tr("Stopping.");
            return hits;
        }
        ensureCache();
        if (m_cache.isEmpty()) {
            if (error) {
                *error = m_lastError.isEmpty()
                    ? tr("No paragraphs have been indexed yet.")
                    : m_lastError;
            }
            return hits;
        }

        QString embedError;
        QVector<QVector<float>> queryVector;
        QVector<QString> one{m_manifest.queryPrefix + query};
        if (!embed(one, &queryVector, &embedError)) {
            if (error) *error = embedError;
            return hits;
        }
        if (queryVector.isEmpty() || queryVector.first().size() != m_dim) {
            if (error) *error = tr("The model returned an unexpected embedding dimension.");
            return hits;
        }

        // Rank a few extra rows: the same paper can be attached to more than
        // one note (separate private copies), and the user should not see the
        // same paragraph twice in the result list.
        QSet<int> allowed;
        if (!noteFilter.isEmpty()) {
            for (int i = 0; i < m_cache.size(); ++i) {
                if (m_cache.at(i).noteId == noteFilter) {
                    allowed.insert(i);
                }
            }
            if (allowed.isEmpty()) {
                if (error) *error = tr("No paragraphs indexed for this note yet.");
                return hits;
            }
        }
        const int candidates = qMin(int(m_cache.size()), qMax(limit * 4, limit));
        const auto ranked = rankVectors(reinterpret_cast<const float *>(m_matrix.constData()),
                                        int(m_cache.size()), m_dim,
                                        queryVector.first().constData(), candidates,
                                        noteFilter.isEmpty() ? nullptr : &allowed);
        hits.reserve(limit);
        QSet<QByteArray> seen;
        for (const ParagraphRank &rank : ranked) {
            const Cached &cached = m_cache.at(rank.index);
            if (seen.contains(cached.blockId)) {
                continue; // the same paper attached to two notes
            }
            seen.insert(cached.blockId);
            ParagraphHit hit;
            hit.ocrDerived = cached.ocrDerived;
            hit.noteId = cached.noteId;
            hit.path = cached.path;
            hit.page = cached.page;
            hit.start = cached.start;
            hit.end = cached.end;
            hit.text = cached.text;
            hit.blockId = cached.blockId;
            hit.score = rank.score;
            hits.append(hit);
            if (hits.size() >= limit) {
                break;
            }
        }
        return hits;
    }

private:
    struct Job
    {
        QString noteId;
        QString path;
        QByteArray docSha;
        QVector<SourceBlock> todo;   // embeddable blocks without a vector yet
        int blockCount = 0;          // embeddable blocks in the document
        int next = 0;
        int total = 0;
        bool extracted = false;
        bool ocrPending = false;
        bool force = false;
        QString ocrData; // OCR recipe the text comes from
    };

    struct Cached
    {
        QByteArray blockId;
        QString noteId;
        QString path;
        int page = 0;
        int start = 0;
        int end = 0;
        QString text;
        bool ocrDerived = false;
    };

    void publish(ParagraphStatus status, const QString &message, int done = 0, int total = 0)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, status, message, done, total] {
            owner->publishStatus(status, message, done, total);
        }, Qt::QueuedConnection);
    }

    void schedule()
    {
        if (m_processing || m_stop) return;
        m_processing = true;
        QMetaObject::invokeMethod(this, [this] { processOne(); }, Qt::QueuedConnection);
    }

    // Continues the current job without clearing m_processing: processOne()
    // yields after every embedding batch so queued searches can interleave.
    void continueProcessing()
    {
        if (m_stop) {
            m_processing = false;
            return;
        }
        QMetaObject::invokeMethod(this, [this] { processOne(); }, Qt::QueuedConnection);
    }

    // Drop vectors whose block is not active for any indexed source: old
    // recipe versions and removed sources. Search never reads them. Runs
    // when the queue drains (open() and every reindex arm it), so a block
    // being embedded is never dropped mid-job.
    void pruneVectors()
    {
        if (!m_db || !m_blocks || m_stop) return;
        QElapsedTimer timer;
        timer.start();
        QSet<QByteArray> docs;
        {
            sqlite3_stmt *stmt = prepare(m_db, "SELECT DISTINCT doc_sha FROM indexed_sources");
            while (stmt && sqlite3_step(stmt) == SQLITE_ROW) {
                docs.insert(QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
                                       sqlite3_column_bytes(stmt, 0)));
            }
            if (stmt) sqlite3_finalize(stmt);
        }
        if (sqlite3_exec(m_db,
                "CREATE TEMP TABLE IF NOT EXISTS keep_vectors(id BLOB PRIMARY KEY);"
                "BEGIN IMMEDIATE; DELETE FROM keep_vectors;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            return;
        }
        sqlite3_stmt *insert = prepare(m_db, "INSERT OR IGNORE INTO keep_vectors(id) VALUES (?1)");
        for (const QByteArray &doc : std::as_const(docs)) {
            for (const QByteArray &id : m_blocks->activeIds(doc)) {
                sqlite3_bind_blob(insert, 1, id.constData(), int(id.size()), SQLITE_TRANSIENT);
                sqlite3_step(insert);
                sqlite3_reset(insert);
            }
        }
        if (insert) sqlite3_finalize(insert);
        int deleted = 0;
        if (sqlite3_exec(m_db, "DELETE FROM block_vectors WHERE block_id NOT IN "
                               "(SELECT id FROM keep_vectors)", nullptr, nullptr, nullptr) == SQLITE_OK) {
            deleted = sqlite3_changes(m_db);
            sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_vectors;", nullptr, nullptr, nullptr);
        } else {
            sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
            return;
        }
        if (deleted > 0) {
            m_cacheDirty = true;
            SourceBlockStore::compact(m_db);
            qInfo("paragraph index: pruned %d stale vectors in %lld ms", deleted,
                  static_cast<long long>(timer.elapsed()));
        }
    }

    void finishCurrent()
    {
        m_current = Job();
        m_haveCurrent = false;
    }

    void processOne()
    {
        if (m_stop) {
            m_processing = false;
            return;
        }
        if (m_haveCurrent
            && (m_cancelled.contains(m_current.noteId + QLatin1Char('\n') + m_current.path)
                || m_cancelledNotes.contains(m_current.noteId))) {
            // A partial batch may have landed while the source was removed.
            if (m_cancelledNotes.contains(m_current.noteId)) {
                removeNote(m_current.noteId);
            } else {
                removeSource(m_current.noteId, m_current.path);
            }
            finishCurrent();
            continueProcessing();
            return;
        }
        if (!m_haveCurrent) {
            if (m_jobs.isEmpty()) {
                m_processing = false;
                if (m_pruneDue) {
                    m_pruneDue = false;
                    pruneVectors();
                }
                if (m_indexedSomething) {
                    m_indexedSomething = false;
                    publish(ParagraphStatus::Ready,
                            tr("Paragraph index ready."), countRows(), countRows());
                } else if (!m_idlePublished) {
                    m_idlePublished = true;
                    const int rows = countRows();
                    if (rows > 0) {
                        publish(ParagraphStatus::Ready,
                                tr("Paragraph index ready (%1 paragraphs).").arg(rows),
                                rows, rows);
                    }
                }
                return;
            }
            m_current = m_jobs.dequeue();
            m_haveCurrent = true;
        }

        Job &job = m_current;
        const QFileInfo info(job.path);

        if (!job.extracted) {
            if (!info.isFile()) {
                finishCurrent();
                continueProcessing();
                return;
            }
            const qint64 size = info.size();
            const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
            job.ocrData = Ocr::usesOcr(job.path) ? Ocr::recipe() : QString();
            QString indexedOcr;
            if (!job.force && unchanged(job.noteId, job.path, size, mtime, &indexedOcr)) {
                // A newer OCR recipe: keep the old paragraphs until the pages
                // have been read again, then read them from the new text.
                if (indexedOcr == job.ocrData
                    || !Ocr::documentChecked(job.path, AnchorResolver::cachedFileSha256(job.path),
                                             job.ocrData)) {
                    finishCurrent();
                    continueProcessing();
                    return;
                }
                job.force = true;
            }
            publish(ParagraphStatus::Indexing, tr("Reading %1…").arg(info.fileName()));
            job.docSha = AnchorResolver::cachedFileSha256(job.path);
            QString extractError;
            const QVector<SourceBlock> blocks = activeBlocks(job, &extractError);
            if (blocks.isEmpty()) {
                if (job.ocrPending) {
                    publish(ParagraphStatus::Ready, tr("Waiting for OCR…"),
                            countRows(), countRows());
                } else {
                    publish(ParagraphStatus::Error,
                            extractError.isEmpty()
                                ? tr("Could not read %1 for paragraph search.").arg(info.fileName())
                                : extractError);
                }
                finishCurrent();
                continueProcessing();
                return;
            }
            job.todo.clear();
            job.blockCount = 0;
            for (const SourceBlock &block : blocks) {
                if (!embeddable(block)) continue;
                ++job.blockCount;
                if (!hasVector(block.id)) job.todo.append(block);
            }
            job.extracted = true;
            job.total = int(job.todo.size());
            job.next = 0;
            if (job.total == 0) {
                // Every block already has its vector (e.g. the same paper in
                // another note): nothing to embed.
                if (!job.ocrPending) {
                    upsertFile(job, size, mtime);
                    m_pruneDue = true;
                }
                m_cacheDirty = true;
                m_indexedSomething = true;
                finishCurrent();
                continueProcessing();
                return;
            }
            QString serverError;
            if (!ensureServer(&serverError)) {
                publish(ParagraphStatus::Error, serverError);
                finishCurrent();
                continueProcessing();
                return;
            }
            publish(ParagraphStatus::Indexing,
                    tr("Embedding %1 (%2 paragraphs)…").arg(info.fileName()).arg(job.total),
                    0, job.total);
        }

        if (job.next >= job.total) {
            if (!job.ocrPending) {
                upsertFile(job, info.size(), info.lastModified().toMSecsSinceEpoch());
                m_pruneDue = true;
            }
            m_cacheDirty = true;
            m_indexedSomething = true;
            finishCurrent();
            continueProcessing();
            return;
        }

        const int count = qMin(kEmbedBatch, job.total - job.next);
        QStringList texts;
        texts.reserve(count);
        for (int i = 0; i < count; ++i) {
            texts.append(m_manifest.documentPrefix
                         + ParagraphSplit::normalizeForEmbedding(job.todo.at(job.next + i).text));
        }

        QString error;
        QVector<QVector<float>> vectors;
        if (!embed(texts, &vectors, &error)) {
            publish(ParagraphStatus::Error, error);
            finishCurrent();
            continueProcessing();
            return;
        }

        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        for (int i = 0; i < count; ++i) {
            const SourceBlock &block = job.todo.at(job.next + i);
            QByteArray blob(reinterpret_cast<const char *>(vectors.at(i).constData()),
                            vectors.at(i).size() * int(sizeof(float)));
            sqlite3_bind_blob(m_insertVector, 1, block.id.constData(), int(block.id.size()),
                              SQLITE_TRANSIENT);
            bindText(m_insertVector, 2, m_manifest.sha256);
            sqlite3_bind_blob(m_insertVector, 3, blob.constData(), int(blob.size()),
                              SQLITE_TRANSIENT);
            run(m_insertVector);
        }
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
        job.next += count;
        m_cacheDirty = true;
        publish(ParagraphStatus::Indexing,
                tr("Embedding %1…").arg(info.fileName()), job.next, job.total);
        continueProcessing();
    }

    // A source with no text worth a vector (a photo) is up to date too.
    bool unchanged(const QString &noteId, const QString &path, qint64 size, qint64 mtime,
                   QString *ocrData)
    {
        if (!m_fileState) return false;
        bindText(m_fileState, 1, noteId);
        bindText(m_fileState, 2, path);
        bool same = false;
        if (sqlite3_step(m_fileState) == SQLITE_ROW) {
            same = sqlite3_column_int64(m_fileState, 0) == size
                && sqlite3_column_int64(m_fileState, 1) == mtime
                && columnText(m_fileState, 2) == m_manifest.sha256
                && quint32(sqlite3_column_int(m_fileState, 3)) == SourceBlockRules::kTextRecipeVersion
                && quint32(sqlite3_column_int(m_fileState, 4)) == SourceBlockRules::kOcrRecipeVersion;
            *ocrData = columnText(m_fileState, 5);
        }
        sqlite3_reset(m_fileState);
        sqlite3_clear_bindings(m_fileState);
        return same;
    }

    // The document's active blocks from the shared block store, parsing and
    // ingesting it first if this is its first time (or a recipe bump). The
    // liquid view uses the very same rows.
    QVector<SourceBlock> activeBlocks(Job &job, QString *error)
    {
        if (!m_blocks || job.docSha.isEmpty()) {
            if (error) *error = tr("The block store is unavailable.");
            return {};
        }
        if (!job.force && m_blocks->isCurrent(job.docSha)) {
            job.ocrPending = false;
            return m_blocks->activeAll(job.docSha);
        }
        const QFileInfo info(job.path);
        bool ocrPending = false;
        const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
            job.path, job.docSha,
            [this, &info](int page, int pages) {
                publish(ParagraphStatus::Indexing,
                        tr("Reading %1 for search").arg(info.fileName()), page, pages);
            },
            error, &ocrPending);
        job.ocrPending = ocrPending;
        if (blocks.isEmpty()) return {};
        if (!m_blocks->ingestAll(job.docSha, blocks,
                                 {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                  {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion},
                                  {QStringLiteral("ocr"), SourceBlockRules::kOcrRecipeVersion}},
                                 error, ocrPending)) {
            return {};
        }
        return m_blocks->activeAll(job.docSha);
    }

    bool hasVector(const QByteArray &blockId)
    {
        sqlite3_bind_blob(m_hasVector, 1, blockId.constData(), int(blockId.size()), SQLITE_TRANSIENT);
        bindText(m_hasVector, 2, m_manifest.sha256);
        const bool found = sqlite3_step(m_hasVector) == SQLITE_ROW;
        sqlite3_reset(m_hasVector);
        sqlite3_clear_bindings(m_hasVector);
        return found;
    }

    void upsertFile(const Job &job, qint64 size, qint64 mtime)
    {
        bindText(m_upsertFile, 1, job.noteId);
        bindText(m_upsertFile, 2, job.path);
        sqlite3_bind_blob(m_upsertFile, 3, job.docSha.constData(), int(job.docSha.size()),
                          SQLITE_TRANSIENT);
        sqlite3_bind_int64(m_upsertFile, 4, size);
        sqlite3_bind_int64(m_upsertFile, 5, mtime);
        bindText(m_upsertFile, 6, m_manifest.sha256);
        sqlite3_bind_int(m_upsertFile, 7, int(SourceBlockRules::kTextRecipeVersion));
        sqlite3_bind_int(m_upsertFile, 8, job.blockCount);
        sqlite3_bind_int(m_upsertFile, 9, int(SourceBlockRules::kOcrRecipeVersion));
        bindText(m_upsertFile, 10, job.ocrData);
        run(m_upsertFile);
    }

    int countRows()
    {
        if (!m_count) return 0;
        int count = 0;
        if (sqlite3_step(m_count) == SQLITE_ROW) count = sqlite3_column_int(m_count, 0);
        sqlite3_reset(m_count);
        return count;
    }

    // Search rows: every indexed (note, source) x its document's active,
    // embeddable blocks that have a vector.
    void ensureCache()
    {
        if (!m_cacheDirty) return;
        m_cache.clear();
        m_matrix.clear();
        m_dim = 0;
        if (!m_db || !m_blocks) return;
        QHash<QByteArray, QByteArray> vectors;
        {
            sqlite3_stmt *stmt = prepare(m_db, "SELECT block_id, vector FROM block_vectors");
            while (stmt && sqlite3_step(stmt) == SQLITE_ROW) {
                vectors.insert(QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
                                          sqlite3_column_bytes(stmt, 0)),
                               QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 1)),
                                          sqlite3_column_bytes(stmt, 1)));
            }
            if (stmt) sqlite3_finalize(stmt);
        }
        QHash<QByteArray, QVector<SourceBlock>> documents;
        sqlite3_stmt *stmt = prepare(m_db, "SELECT note_id, path, doc_sha FROM indexed_sources");
        while (stmt && sqlite3_step(stmt) == SQLITE_ROW) {
            const QString noteId = columnText(stmt, 0);
            const QString path = columnText(stmt, 1);
            const QByteArray docSha(static_cast<const char *>(sqlite3_column_blob(stmt, 2)),
                                    sqlite3_column_bytes(stmt, 2));
            auto doc = documents.find(docSha);
            if (doc == documents.end()) doc = documents.insert(docSha, m_blocks->activeAll(docSha));
            for (const SourceBlock &block : doc.value()) {
                if (!embeddable(block)) continue;
                auto vector = vectors.constFind(block.id);
                if (vector == vectors.cend()) continue;
                const int dim = int(vector.value().size() / qsizetype(sizeof(float)));
                if (dim <= 0) continue;
                if (m_dim == 0) m_dim = dim;
                if (dim != m_dim) continue;
                Cached cached;
                cached.blockId = block.id;
                cached.noteId = noteId;
                cached.path = path;
                cached.page = block.page;
                cached.start = block.textStart;
                cached.end = block.textEnd;
                cached.text = block.text;
                cached.ocrDerived = block.recipe == QLatin1String("ocr");
                m_cache.append(cached);
                m_matrix.append(vector.value());
            }
        }
        if (stmt) sqlite3_finalize(stmt);
        m_cacheDirty = false;
    }

    bool embed(const QVector<QString> &texts, QVector<QVector<float>> *out, QString *error)
    {
        out->clear();
        if (!ensureServer(error)) return false;

        QJsonArray input;
        for (const QString &text : texts) input.append(text);
        QJsonObject payload;
        payload.insert(QStringLiteral("model"), QStringLiteral("harrier"));
        payload.insert(QStringLiteral("input"), input);
        const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);

        int status = 0;
        QString httpError;
        const QByteArray response = httpRequest(QStringLiteral("POST"),
                                                QStringLiteral("/v1/embeddings"),
                                                body, 120000, &status, &httpError);
        if (response.isEmpty()) {
            if (error) *error = httpError.isEmpty() ? tr("The model did not respond.") : httpError;
            return false;
        }
        if (status != 200) {
            if (error) {
                *error = tr("The model returned HTTP %1: %2")
                             .arg(status)
                             .arg(QString::fromUtf8(response).left(160));
            }
            return false;
        }
        const QJsonObject object = QJsonDocument::fromJson(response).object();
        const QJsonArray data = object.value(QStringLiteral("data")).toArray();
        if (data.size() != texts.size()) {
            if (error) {
                *error = tr("The model returned %1 embeddings for %2 inputs.")
                             .arg(data.size()).arg(texts.size());
            }
            return false;
        }
        QVector<QPair<int, QVector<float>>> ordered;
        ordered.reserve(data.size());
        for (const QJsonValue &value : data) {
            const QJsonObject item = value.toObject();
            const QJsonArray embedding = item.value(QStringLiteral("embedding")).toArray();
            if (embedding.size() != m_manifest.embeddingDim) {
                if (error) {
                    *error = tr("The model returned a %1-dimensional embedding (expected %2).")
                                 .arg(embedding.size()).arg(m_manifest.embeddingDim);
                }
                return false;
            }
            QVector<float> vector;
            vector.reserve(embedding.size());
            double squares = 0;
            for (const QJsonValue &component : embedding) {
                const float f = float(component.toDouble());
                vector.append(f);
                squares += double(f) * f;
            }
            const double norm = std::sqrt(squares);
            if (norm > 0) {
                for (float &f : vector) f = float(double(f) / norm);
            }
            ordered.append({item.value(QStringLiteral("index")).toInt(), vector});
        }
        std::sort(ordered.begin(), ordered.end(),
                  [](const auto &a, const auto &b) { return a.first < b.first; });
        out->reserve(ordered.size());
        for (auto &pair : ordered) out->append(std::move(pair.second));
        return true;
    }

    bool ensureServer(QString *error)
    {
        if (m_process && m_process->state() == QProcess::Running && !m_endpoint.isEmpty()) {
            return true;
        }
        if (m_stop) {
            if (error) *error = tr("Stopping.");
            return false;
        }
        if (!m_lastError.isEmpty() && QDateTime::currentDateTime() < m_retryAt) {
            if (error) *error = m_lastError;
            return false;
        }

        if (!m_verified) {
            publish(ParagraphStatus::Starting, tr("Checking the paragraph model…"));
            m_modelPath = ModelFiles::findModel();
            if (m_stop.load()) {
                if (error) *error = tr("Stopping.");
                return false;
            }
            if (m_modelPath.isEmpty() || !QFileInfo(m_modelPath).isFile()) {
                return fail(tr("Paragraph model not found. Expected %1 (or set "
                               "MYELIN_HARRIER_MODEL).")
                                .arg(ModelFiles::defaultModelPath()), error);
            }
            const qint64 size = QFileInfo(m_modelPath).size();
            if (size != m_manifest.sizeBytes) {
                return fail(tr("%1 is %2 bytes; the pinned model is %3 bytes.")
                                .arg(m_modelPath).arg(size).arg(m_manifest.sizeBytes), error);
            }
            const QByteArray sha = AnchorResolver::cachedFileSha256(m_modelPath);
            if (m_stop.load()) {
                if (error) *error = tr("Stopping.");
                return false;
            }
            if (QString::fromLatin1(sha.toHex()) != m_manifest.sha256) {
                return fail(tr("%1 does not match the pinned SHA-256 %2… — refusing to load it.")
                                .arg(m_modelPath)
                                .arg(m_manifest.sha256.left(16)), error);
            }
            m_serverPath = ModelFiles::findLlamaServer();
            if (m_serverPath.isEmpty()) {
                return fail(tr("llama-server not found. Put it in %1 or set "
                               "MYELIN_LLAMA_SERVER.")
                                .arg(ModelFiles::defaultServerPath()), error);
            }
            m_verified = true;
        }

        publish(ParagraphStatus::Starting, tr("Starting the paragraph model…"));
        stopServer();
        const int port = freePort();
        m_process = new QProcess(this);
        m_process->setProcessChannelMode(QProcess::MergedChannels);
        m_serverLog.clear();
        connect(m_process, &QProcess::readyRead, this, [this] {
            m_serverLog.append(m_process->readAll());
            if (m_serverLog.size() > kServerLogLimit) {
                m_serverLog = m_serverLog.right(kServerLogLimit);
            }
        });

        QStringList args = m_manifest.serveFlags;
        for (int i = 0; i + 1 < args.size(); ++i) {
            if (args.at(i) == QLatin1String("--n-gpu-layers")) {
                args[i + 1] = m_useGpu ? QStringLiteral("99") : QStringLiteral("0");
            }
        }
        args << QStringLiteral("--model") << m_modelPath
             << QStringLiteral("--host") << QStringLiteral("127.0.0.1")
             << QStringLiteral("--port") << QString::number(port);
        // LM Studio's CUDA backend needs its sibling libraries and the CUDA
        // vendor directory on LD_LIBRARY_PATH; resolve the symlink so a
        // bin/llama-server link into the backend still works.
        QProcessEnvironment processEnvironment = QProcessEnvironment::systemEnvironment();
        const QString canonical = QFileInfo(m_serverPath).canonicalFilePath();
        if (canonical.contains(QLatin1String("/.lmstudio/extensions/backends/"))) {
            QStringList libraryDirs;
            libraryDirs.append(QFileInfo(canonical).absolutePath());
            const QDir vendor(QFileInfo(QFileInfo(canonical).absolutePath())
                                  .dir().filePath(QStringLiteral("vendor")));
            const QStringList vendorDirs = vendor.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QString &dirName : vendorDirs) {
                if (dirName.contains(QLatin1String("cuda12"))
                    || dirName.contains(QLatin1String("cuda"))) {
                    libraryDirs.append(vendor.filePath(dirName));
                }
            }
            QString libraryPath = libraryDirs.join(QLatin1Char(':'));
            const QString existing = processEnvironment.value(QStringLiteral("LD_LIBRARY_PATH"));
            if (!existing.isEmpty()) {
                libraryPath += QLatin1Char(':') + existing;
            }
            processEnvironment.insert(QStringLiteral("LD_LIBRARY_PATH"), libraryPath);
        }
        m_process->setEnvironment(processEnvironment.toStringList());
#if defined(Q_OS_LINUX) && QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        // A crashed/killed app must not leave a 379 MB model server holding
        // the GPU. The child is signalled when its parent dies.
        m_process->setChildProcessModifier([] {
            // This llama-server build ignores SIGTERM; SIGKILL still ensures
            // an abandoned model does not keep the GPU after a crash.
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() == 1) {
                _exit(0); // parent died before prctl took effect
            }
        });
#endif
        m_process->start(m_serverPath, args);
        if (!m_process->waitForStarted(5000)) {
            return fail(tr("llama-server did not start: %1").arg(m_process->errorString()), error);
        }
        m_endpoint = QStringLiteral("http://127.0.0.1:%1").arg(port);

        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 20000) {
            if (m_stop) {
                stopServer();
                if (error) *error = tr("Stopping.");
                return false;
            }
            if (m_process->state() != QProcess::Running) {
                return fail(tr("llama-server exited while loading:\n%1")
                                .arg(QString::fromUtf8(m_serverLog).right(600)), error);
            }
            int status = 0;
            QString httpError;
            const QByteArray body = httpRequest(QStringLiteral("GET"),
                                                QStringLiteral("/health"), {},
                                                800, &status, &httpError);
            if (status == 200 && body.contains("\"ok\"")) {
                m_lastError.clear();
                // End the "Starting…" state: a start triggered by a search
                // (not indexing) would otherwise leave it showing forever.
                const int rows = countRows();
                publish(ParagraphStatus::Ready, tr("Paragraph model ready."), rows, rows);
                return true;
            }
            QThread::msleep(120);
        }
        return fail(tr("The paragraph model did not become ready in time.\n%1")
                        .arg(QString::fromUtf8(m_serverLog).right(600)), error);
    }

    bool fail(const QString &message, QString *error)
    {
        stopServer();
        m_lastError = message;
        m_retryAt = QDateTime::currentDateTime().addSecs(60);
        publish(ParagraphStatus::Error, message);
        if (error) *error = message;
        return false;
    }

    void stopServer()
    {
        if (!m_process) {
            m_endpoint.clear();
            return;
        }
        if (m_process->state() != QProcess::NotRunning) {
            m_process->terminate();
            if (!m_process->waitForFinished(800)) {
                m_process->kill();
                m_process->waitForFinished(2000);
            }
        }
        delete m_process;
        m_process = nullptr;
        m_endpoint.clear();
    }

    QByteArray httpRequest(const QString &method, const QString &path,
                           const QByteArray &body, int timeoutMs, int *status,
                           QString *error)
    {
        if (m_endpoint.isEmpty()) {
            if (error) *error = tr("The paragraph model is not running.");
            return {};
        }
        if (!m_nam) m_nam = new QNetworkAccessManager(this);
        QNetworkRequest request(QUrl(m_endpoint + path));
        request.setHeader(QNetworkRequest::ContentTypeHeader,
                          QStringLiteral("application/json"));
        QNetworkReply *reply = method == QLatin1String("POST")
            ? m_nam->post(request, body)
            : m_nam->get(request);

        QEventLoop loop;
        QTimer tick;
        tick.setInterval(100);
        bool timedOut = false;
        QElapsedTimer elapsed;
        elapsed.start();
        QObject::connect(&tick, &QTimer::timeout, &loop, [&] {
            if (m_stop) {
                reply->abort();
                loop.quit();
                return;
            }
            if (elapsed.elapsed() > timeoutMs) {
                timedOut = true;
                reply->abort();
                loop.quit();
            }
        });
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        tick.start();
        loop.exec();
        tick.stop();

        if (status) *status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        if (timedOut) {
            if (error) *error = tr("The paragraph model timed out.");
        } else if (reply->error() != QNetworkReply::NoError && data.isEmpty()) {
            if (error) *error = reply->errorString();
        }
        reply->deleteLater();
        return data;
    }

    ParagraphIndex *m_owner = nullptr;
    QString m_dbPath;
    ModelManifest m_manifest;
    sqlite3 *m_db = nullptr;
    sqlite3_stmt *m_fileState = nullptr;
    sqlite3_stmt *m_insertVector = nullptr;
    sqlite3_stmt *m_hasVector = nullptr;
    sqlite3_stmt *m_upsertFile = nullptr;
    sqlite3_stmt *m_deleteFile = nullptr;
    sqlite3_stmt *m_count = nullptr;
    sqlite3_stmt *m_deleteNoteFiles = nullptr;
    std::unique_ptr<SourceBlockStore> m_blocks;

    QQueue<Job> m_jobs;
    Job m_current;
    bool m_haveCurrent = false;
    bool m_processing = false;
    bool m_pruneDue = true; // once per session, and after each reindex
    bool m_indexedSomething = false;
    bool m_idlePublished = false;
    QSet<QString> m_cancelled;
    QSet<QString> m_cancelledNotes;
    bool m_cacheDirty = true;
    QVector<Cached> m_cache;
    QByteArray m_matrix;
    int m_dim = 0;

    QNetworkAccessManager *m_nam = nullptr;
    QProcess *m_process = nullptr;
    QString m_endpoint;
    QByteArray m_serverLog;
    QString m_serverPath;
    QString m_modelPath;
    bool m_verified = false;
    bool m_useGpu = true;
    QString m_lastError;
    QDateTime m_retryAt;
    std::atomic<bool> m_stop{false};
};

ParagraphIndex::ParagraphIndex(const QString &databasePath, bool useGpu, QObject *parent)
    : QObject(parent)
    , m_state(std::make_shared<SharedState>())
    , m_thread(new QThread(this))
    , m_worker(new Worker(this, databasePath, useGpu))
    , m_useGpu(useGpu)
{
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("paragraph-index"));
    m_thread->start(QThread::LowPriority);
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] { worker->open(); },
                              Qt::BlockingQueuedConnection);
}

ParagraphIndex::~ParagraphIndex()
{
    // Cooperative shutdown: in-flight HTTP requests abort on the stop tick,
    // extraction checks thread interruption between pages, and server
    // startup loops poll the stop flag. No QThread::terminate() (which could
    // interrupt SQLite or leave the child process behind).
    m_state->alive.store(false);
    m_worker->requestStop();
    m_thread->requestInterruption();
    m_thread->quit();
    m_thread->wait();
}

void ParagraphIndex::publishStatus(ParagraphStatus status, const QString &message,
                                   int done, int total)
{
    m_status = status;
    m_statusMessage = message;
    emit statusChanged(status, message, done, total);
}

void ParagraphIndex::indexSource(const QString &noteId, const QString &path, bool force)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, noteId, path, force] {
        worker->indexSource(noteId, path, force);
    }, Qt::QueuedConnection);
}

void ParagraphIndex::removeSource(const QString &noteId, const QString &path)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, noteId, path] {
        worker->removeSource(noteId, path);
    }, Qt::QueuedConnection);
}

void ParagraphIndex::removeNote(const QString &noteId)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, noteId] {
        worker->removeNote(noteId);
    }, Qt::QueuedConnection);
}

void ParagraphIndex::setUseGpu(bool useGpu)
{
    if (m_useGpu == useGpu) {
        return;
    }
    m_useGpu = useGpu;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, useGpu] {
        worker->setUseGpu(useGpu);
    }, Qt::QueuedConnection);
}

quint64 ParagraphIndex::searchAsync(const QString &query, int limit, QObject *receiver,
                                    Callback done, const QString &noteFilter)
{
    const std::shared_ptr<SharedState> state = m_state;
    const quint64 generation = ++state->generation;
    QPointer<QObject> target(receiver);
    QMetaObject::invokeMethod(m_worker, [this, state, generation, query, limit, target, done, noteFilter] {
        if (!state->alive.load() || generation != state->generation.load()) {
            return;
        }
        QString error;
        const QVector<ParagraphHit> hits = m_worker->searchBlocking(query, limit, &error, noteFilter);
        if (!state->alive.load() || generation != state->generation.load() || !target) {
            return;
        }
        QMetaObject::invokeMethod(target, [state, generation, hits, error, done] {
            if (state->alive.load() && generation == state->generation.load()) {
                done(generation, hits, error);
            }
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return generation;
}

QVector<ParagraphHit> ParagraphIndex::search(const QString &query, int limit, QString *error,
                                             const QString &noteFilter)
{
    QVector<ParagraphHit> hits;
    QMetaObject::invokeMethod(m_worker, [&] {
        hits = m_worker->searchBlocking(query, limit, error, noteFilter);
    }, Qt::BlockingQueuedConnection);
    return hits;
}

void ParagraphIndex::flush()
{
    for (;;) {
        bool idle = false;
        QMetaObject::invokeMethod(m_worker, [worker = m_worker, &idle] {
            idle = worker->idle();
        }, Qt::BlockingQueuedConnection);
        if (idle) {
            break;
        }
        QThread::msleep(10);
    }
}
