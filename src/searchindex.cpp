#include "searchindex.h"

#include "sourceblock.h"
#include "ocr.h"

#include <QDateTime>
#include <QFileInfo>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QPointer>
#include <QRegularExpression>
#include <QTextDocument>
#include <QThread>

#include <sqlite3.h>

#include <algorithm>
#include <atomic>

namespace {

const char *kSchema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA temp_store = MEMORY;
PRAGMA mmap_size = 67108864;
PRAGMA cache_size = -16384;
CREATE VIRTUAL TABLE IF NOT EXISTS notes_fts USING fts5(
    note_id UNINDEXED, title, body,
    tokenize = 'unicode61 remove_diacritics 2', prefix = '2 3');
CREATE VIRTUAL TABLE IF NOT EXISTS pages_fts USING fts5(
    note_id UNINDEXED, path UNINDEXED, page UNINDEXED, text,
    tokenize = 'unicode61 remove_diacritics 2', prefix = '2 3');
INSERT INTO notes_fts(notes_fts, rank) VALUES ('rank', 'bm25(0.0, 10.0, 1.0)');
CREATE TABLE IF NOT EXISTS index_meta(key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE IF NOT EXISTS indexed_files(
    note_id TEXT NOT NULL, path TEXT NOT NULL, size INTEGER, mtime INTEGER,
    PRIMARY KEY (note_id, path));
)SQL";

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
    // The OCR recipe a PDF/image was indexed with ('' = before this column).
    sqlite3_exec(db, "ALTER TABLE indexed_files ADD COLUMN ocr_recipe TEXT NOT NULL DEFAULT ''",
                 nullptr, nullptr, nullptr);
    // Bump when page text extraction changes: forgets file states so every
    // source is re-indexed once with the new rules.
    sqlite3_exec(db,
        "BEGIN;"
        // 5: OCR page text is layout-refined (OcrLayout v1).
        "DELETE FROM indexed_files WHERE (SELECT value FROM index_meta WHERE key='extract') IS NOT '5';"
        "INSERT OR REPLACE INTO index_meta(key, value) VALUES ('extract', '5');"
        "COMMIT;", nullptr, nullptr, nullptr);
    return db;
}

sqlite3_stmt *prepare(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v3(db, sql, -1, SQLITE_PREPARE_PERSISTENT, &stmt, nullptr);
    return stmt;
}

void bind(sqlite3_stmt *stmt, int index, const QString &value)
{
    const QByteArray utf8 = value.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

QString column(sqlite3_stmt *stmt, int index)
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

} // namespace

// Owns the write connection; lives on the worker thread.
class SearchIndex::Worker : public QObject
{
public:
    explicit Worker(const QString &path) : m_path(path) {}
    SearchIndex *m_owner = nullptr;

    void reportProgress(const QString &path, int done, int total)
    {
        if (!m_owner) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, done, total] {
            emit owner->sourceProgress(path, done, total);
        }, Qt::QueuedConnection);
    }
    void reportFinished(const QString &path)
    {
        if (!m_owner) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path] {
            emit owner->sourceFinished(path);
        }, Qt::QueuedConnection);
    }
    ~Worker() override
    {
        for (sqlite3_stmt *s : {m_deleteNote, m_insertNote, m_deletePages, m_insertPage,
                                m_fileState, m_setFile, m_deleteFile, m_deleteNoteFiles,
                                m_deleteNotePages, m_deletePage}) {
            sqlite3_finalize(s);
        }
        // Fold the write-ahead log into the database and shrink it to zero on
        // exit; SQLite never shrinks the -wal file by itself.
        if (m_db) sqlite3_wal_checkpoint_v2(m_db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        sqlite3_close(m_db);
    }

    void open()
    {
        m_db = openDb(m_path);
        if (!m_db) return;
        m_deleteNote = prepare(m_db, "DELETE FROM notes_fts WHERE note_id = ?1");
        m_insertNote = prepare(m_db, "INSERT INTO notes_fts(note_id, title, body) VALUES (?1, ?2, ?3)");
        m_deletePages = prepare(m_db, "DELETE FROM pages_fts WHERE note_id = ?1 AND path = ?2");
        m_insertPage = prepare(m_db, "INSERT INTO pages_fts(note_id, path, page, text) VALUES (?1, ?2, ?3, ?4)");
        m_deletePage = prepare(m_db, "DELETE FROM pages_fts WHERE note_id = ?1 AND path = ?2 AND page = ?3");
        m_fileState = prepare(m_db, "SELECT size, mtime, ocr_recipe FROM indexed_files WHERE note_id = ?1 AND path = ?2");
        m_setFile = prepare(m_db, "INSERT OR REPLACE INTO indexed_files(note_id, path, size, mtime, ocr_recipe) VALUES (?1, ?2, ?3, ?4, ?5)");
        m_deleteFile = prepare(m_db, "DELETE FROM indexed_files WHERE note_id = ?1 AND path = ?2");
        m_deleteNoteFiles = prepare(m_db, "DELETE FROM indexed_files WHERE note_id = ?1");
        m_deleteNotePages = prepare(m_db, "DELETE FROM pages_fts WHERE note_id = ?1");
    }

    void indexNote(const QString &id, const QString &title, const QString &body)
    {
        if (!m_db) return;
        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        bind(m_deleteNote, 1, id);
        run(m_deleteNote);
        bind(m_insertNote, 1, id);
        bind(m_insertNote, 2, title);
        bind(m_insertNote, 3, body);
        run(m_insertNote);
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    }

    void removeNote(const QString &id)
    {
        if (!m_db) return;
        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        for (sqlite3_stmt *s : {m_deleteNote, m_deleteNotePages, m_deleteNoteFiles}) {
            bind(s, 1, id);
            run(s);
        }
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    }

    void removeSource(const QString &noteId, const QString &path)
    {
        if (!m_db) return;
        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        for (sqlite3_stmt *s : {m_deletePages, m_deleteFile}) {
            bind(s, 1, noteId);
            bind(s, 2, path);
            run(s);
        }
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    }

    void indexPage(const QString &noteId, const QString &path, int page, const QString &text)
    {
        if (!m_db || m_stop.load() || text.trimmed().isEmpty()) return;
        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        bind(m_deletePage, 1, noteId);
        bind(m_deletePage, 2, path);
        sqlite3_bind_int(m_deletePage, 3, page);
        run(m_deletePage);
        bind(m_insertPage, 1, noteId);
        bind(m_insertPage, 2, path);
        sqlite3_bind_int(m_insertPage, 3, page);
        bind(m_insertPage, 4, text);
        run(m_insertPage);
        // More pages may follow: not indexed until the finished source is, so
        // quitting in between can't leave it half done for good.
        bind(m_deleteFile, 1, noteId);
        bind(m_deleteFile, 2, path);
        run(m_deleteFile);
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    }

    void requestStop() { m_stop.store(true); }

    void indexSource(const QString &noteId, const QString &path, bool force)
    {
        if (!m_db || m_stop.load()) return;
        const QFileInfo info(path);
        if (!info.isFile()) {
            removeSource(noteId, path);
            return;
        }
        const qint64 size = info.size();
        const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
        bind(m_fileState, 1, noteId);
        bind(m_fileState, 2, path);
        const bool unchanged = sqlite3_step(m_fileState) == SQLITE_ROW
            && sqlite3_column_int64(m_fileState, 0) == size
            && sqlite3_column_int64(m_fileState, 1) == mtime;
        const QString indexedRecipe = unchanged ? column(m_fileState, 2) : QString();
        sqlite3_reset(m_fileState);
        sqlite3_clear_bindings(m_fileState);
        const QString ocrRecipe = Ocr::usesOcr(path) ? Ocr::recipe() : QString();
        if (unchanged && !force) {
            // The common case at startup: no extraction at all.
            if (indexedRecipe == ocrRecipe) return;
            // A newer OCR recipe: keep the old text searchable until the
            // pages have been read again.
            if (!Ocr::documentChecked(path, AnchorResolver::cachedFileSha256(path), ocrRecipe)) return;
        }

        // Only changed sources get here; the bar shows the page count.
        struct Finish {
            Worker *w; QString path;
            ~Finish() { w->reportFinished(path); }
        } finish{this, path};
        QVector<QString> pages;
        bool ocrPending = false;
        if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
            QPdfDocument doc;
            if (doc.load(path) != QPdfDocument::Error::None) return;
            const QByteArray docSha = AnchorResolver::fileSha256(path);
            const QString recipe = Ocr::recipe();
            const bool hasOcr = OcrCache::instance().hasOcrPages(docSha, recipe);
            pages.reserve(doc.pageCount());
            for (int p = 0; p < doc.pageCount(); ++p) {
                if (m_stop.load() || QThread::currentThread()->isInterruptionRequested()) return;
                reportProgress(path, p, doc.pageCount());
                const QString native = doc.getAllText(p).text();
                QString text = native;
                OcrPage ocr;
                if (hasOcr && OcrCache::instance().page(docSha, p, &ocr, recipe) && ocr.valid()) {
                    // Mixed pages preserve exact native text and add OCR text
                    // for raster regions; a full scan has no native text.
                    if (!native.trimmed().isEmpty() && !ocr.text.trimmed().isEmpty()) {
                        text = native + QStringLiteral("\n") + ocr.text;
                    } else if (!ocr.text.trimmed().isEmpty()) {
                        text = ocr.text;
                    }
                } else if (Ocr::needsOcr(native)
                           && !OcrCache::instance().checked(docSha, p, recipe)) {
                    ocrPending = true;
                    text.clear();
                }
                // Rejoin words hyphenated at line breaks: pdfium emits U+FFFE
                // there, which the tokenizer would treat as a word boundary,
                // so "research" wouldn't match "re-/search".
                static const QRegularExpression hyphenBreak(QStringLiteral("[\\x{FFFE}\\x{00AD}]\\s*"));
                text.replace(hyphenBreak, QString());
                pages.append(text);
            }
        } else if (Ocr::isImagePath(path)) {
            reportProgress(path, 0, 1);
            const QByteArray docSha = AnchorResolver::fileSha256(path);
            const QString recipe = Ocr::recipe();
            OcrPage ocr;
            if (OcrCache::instance().page(docSha, 0, &ocr, recipe) && ocr.valid()) {
                pages.append(ocr.text);
            } else {
                if (!OcrCache::instance().checked(docSha, 0, recipe)) ocrPending = true;
                pages.append(QString());
            }
        } else {
            // Text sources (txt/md/html/epub) have no pages. Use the same
            // loader as the reader and block extractor so HTML/EPUB index
            // their visible text rather than markup, then split it into
            // ~3000-character sections: FTS5 ranking and snippet() cost grows
            // with row size, and one book-sized row made a common-word query
            // take seconds. Sections keep every row page-sized.
            bool plain = false;
            const QString raw = SourceBlockExtractor::sourceContent(path, &plain);
            if (m_stop.load() || QThread::currentThread()->isInterruptionRequested()) return;
            if (raw.isNull()) return;
            QString text = raw;
            if (!plain) {
                QTextDocument document;
                document.setHtml(raw);
                text = document.toPlainText();
            }
            constexpr qsizetype kSection = 3000;
            qsizetype from = 0;
            while (from < text.size()) {
                if (m_stop.load() || QThread::currentThread()->isInterruptionRequested()) return;
                qsizetype to = qMin(from + kSection, text.size());
                if (to < text.size()) {
                    const qsizetype space = text.lastIndexOf(QLatin1Char(' '), to);
                    if (space > from) to = space;
                }
                pages.append(text.mid(from, to - from));
                from = to;
            }
        }

        if (m_stop.load() || QThread::currentThread()->isInterruptionRequested()) return;
        sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);
        bind(m_deletePages, 1, noteId);
        bind(m_deletePages, 2, path);
        run(m_deletePages);
        for (int p = 0; p < pages.size(); ++p) {
            if (m_stop.load() || QThread::currentThread()->isInterruptionRequested()) {
                sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
                return;
            }
            if (pages.at(p).trimmed().isEmpty()) continue;
            bind(m_insertPage, 1, noteId);
            bind(m_insertPage, 2, path);
            sqlite3_bind_int(m_insertPage, 3, p);
            bind(m_insertPage, 4, pages.at(p));
            run(m_insertPage);
        }
        if (m_stop.load()) {
            sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
            return;
        }
        if (ocrPending) {
            // OCR is still in progress: keep any native pages visible, but
            // leave the source unmarked so the completion signal reindexes it.
            bind(m_deleteFile, 1, noteId);
            bind(m_deleteFile, 2, path);
            run(m_deleteFile);
        } else {
            bind(m_setFile, 1, noteId);
            bind(m_setFile, 2, path);
            sqlite3_bind_int64(m_setFile, 3, size);
            sqlite3_bind_int64(m_setFile, 4, mtime);
            bind(m_setFile, 5, ocrRecipe);
            run(m_setFile);
        }
        sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    }

private:
    QString m_path;
    sqlite3 *m_db = nullptr;
    std::atomic<bool> m_stop{false};
    sqlite3_stmt *m_deleteNote = nullptr, *m_insertNote = nullptr, *m_deletePages = nullptr,
                 *m_insertPage = nullptr, *m_deletePage = nullptr, *m_fileState = nullptr,
                 *m_setFile = nullptr, *m_deleteFile = nullptr, *m_deleteNoteFiles = nullptr,
                 *m_deleteNotePages = nullptr;
};

SearchIndex::SearchIndex(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_state(std::make_shared<SharedState>())
    , m_thread(new QThread(this))
    , m_worker(new Worker(databasePath))
{
    m_worker->m_owner = this;
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("search-index"));
    m_thread->start(QThread::LowPriority);
    // Create the schema on the worker first, then open the read connection.
    QMetaObject::invokeMethod(m_worker, [w = m_worker] { w->open(); }, Qt::BlockingQueuedConnection);

    m_readerThread = new QThread(this);
    m_readerThread->setObjectName(QStringLiteral("search-reader"));
    m_reader = new QObject;
    m_reader->moveToThread(m_readerThread);
    connect(m_readerThread, &QThread::finished, m_reader, &QObject::deleteLater);
    m_readerThread->start();

    m_db = openDb(databasePath);
    if (m_db) {
        // Step 1 ranks with no auxiliary functions besides bm25 (`rank`,
        // title weighted 10x). Step 2 builds a snippet only for rows shown.
        // A single query with snippet() in the select list computes it for
        // every match before sorting; a rank-then-IN subquery runs MATCH twice.
        m_noteRank = prepare(m_db,
            "SELECT rowid, rank FROM notes_fts WHERE notes_fts MATCH ?1 ORDER BY rank LIMIT ?2");
        m_noteRow = prepare(m_db,
            "SELECT note_id, title, snippet(notes_fts, -1, char(2), char(3), '…', 12) "
            "FROM notes_fts WHERE notes_fts MATCH ?1 AND rowid = ?2");
        m_pageRank = prepare(m_db,
            "SELECT rowid, rank FROM pages_fts WHERE pages_fts MATCH ?1 ORDER BY rank LIMIT ?2");
        m_pageRow = prepare(m_db,
            "SELECT note_id, path, page, snippet(pages_fts, 3, char(2), char(3), '…', 12) "
            "FROM pages_fts WHERE pages_fts MATCH ?1 AND rowid = ?2");
    }
}

SearchIndex::~SearchIndex()
{
    // Reject callbacks first, then cooperate with the reader and writer:
    // queries are interrupted through sqlite3 and source extraction checks
    // the stop flag between pages/sections, so both threads drain promptly.
    m_state->alive.store(false);
    m_worker->requestStop();
    m_thread->requestInterruption();
    if (m_db) sqlite3_interrupt(m_db);
    m_readerThread->quit();
    m_readerThread->wait();
    // Close the read connection first so the writer's TRUNCATE checkpoint
    // isn't blocked by an open reader.
    for (sqlite3_stmt *stmt : {m_noteRank, m_noteRow, m_pageRank, m_pageRow}) {
        sqlite3_finalize(stmt);
    }
    sqlite3_close(m_db);
    m_db = nullptr;
    m_noteRank = m_noteRow = m_pageRank = m_pageRow = nullptr;
    m_thread->quit();
    m_thread->wait();
}

void SearchIndex::indexNote(const QString &noteId, const QString &title, const QString &body)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, noteId, title, body] {
        w->indexNote(noteId, title, body);
    }, Qt::QueuedConnection);
}

void SearchIndex::removeNote(const QString &noteId)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, noteId] { w->removeNote(noteId); },
                              Qt::QueuedConnection);
}

void SearchIndex::indexSource(const QString &noteId, const QString &path, bool force)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, noteId, path, force] {
        w->indexSource(noteId, path, force);
    }, Qt::QueuedConnection);
}

void SearchIndex::indexPage(const QString &noteId, const QString &path, int page,
                            const QString &text)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, noteId, path, page, text] {
        w->indexPage(noteId, path, page, text);
    }, Qt::QueuedConnection);
}

void SearchIndex::removeSource(const QString &noteId, const QString &path)
{
    QMetaObject::invokeMethod(m_worker, [w = m_worker, noteId, path] { w->removeSource(noteId, path); },
                              Qt::QueuedConnection);
}

void SearchIndex::flush()
{
    QMetaObject::invokeMethod(m_worker, [] {}, Qt::BlockingQueuedConnection);
}

namespace {
QStringList ftsQueryWords(const QString &text)
{
    QStringList words;
    QString word;
    auto flushWord = [&] {
        if (!word.isEmpty()) {
            words.append(word);
            word.clear();
        }
    };
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) {
            word += c; // quotes and operators never reach FTS5
        } else {
            flushWord();
        }
    }
    flushWord();
    return words;
}

QStringList ftsQueryTerms(const QString &text)
{
    QStringList terms;
    for (const QString &word : ftsQueryWords(text)) {
        // Single characters match a huge share of all words and gain little;
        // the prefix index covers 2- and 3-character prefixes.
        if (word.size() >= 2) {
            terms.append(QLatin1Char('"') + word + QStringLiteral("\"*"));
        }
    }
    return terms;
}

QString ftsPhraseQuery(const QString &text)
{
    const QStringList words = ftsQueryWords(text);
    if (words.size() < 2) return {};
    return QLatin1Char('"') + words.join(QLatin1Char(' ')) + QStringLiteral("*\"");
}
} // namespace

QString SearchIndex::toFtsQuery(const QString &text)
{
    return ftsQueryTerms(text).join(QLatin1Char(' '));
}

quint64 SearchIndex::searchAsync(const QString &text, int limit, QObject *receiver, Callback done)
{
    const std::shared_ptr<SharedState> state = m_state;
    const quint64 generation = ++state->generation;
    if (m_db) {
        sqlite3_interrupt(m_db); // abort a stale query mid-flight (thread-safe)
    }
    QPointer<QObject> target(receiver);
    QMetaObject::invokeMethod(m_reader, [this, state, generation, text, limit, target, done] {
        if (!state->alive.load() || generation != state->generation.load()) {
            return; // superseded before it started
        }
        const QVector<Hit> hits = runQuery(text, limit);
        if (!state->alive.load() || generation != state->generation.load() || !target) {
            return;
        }
        QMetaObject::invokeMethod(target, [state, generation, hits, done] {
            if (state->alive.load() && generation == state->generation.load()) {
                done(generation, hits);
            }
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return generation;
}

QVector<SearchIndex::Hit> SearchIndex::search(const QString &text, int limit)
{
    QVector<Hit> hits;
    QMetaObject::invokeMethod(m_reader, [&] { hits = runQuery(text, limit); },
                              Qt::BlockingQueuedConnection);
    return hits;
}

QVector<SearchIndex::Hit> SearchIndex::runQuery(const QString &text, int limit) const
{
    QVector<Hit> hits;
    const QStringList terms = ftsQueryTerms(text);
    if (!m_db || terms.isEmpty()) {
        return hits;
    }
    auto runFts = [&](const QString &ftsQuery) {
        QVector<Hit> batch;
        auto collect = [&](sqlite3_stmt *rankStmt, sqlite3_stmt *rowStmt, Hit::Kind kind) {
            QVector<QPair<sqlite3_int64, double>> top;
            bind(rankStmt, 1, ftsQuery);
            sqlite3_bind_int(rankStmt, 2, limit);
            while (sqlite3_step(rankStmt) == SQLITE_ROW) {
                top.append({sqlite3_column_int64(rankStmt, 0), sqlite3_column_double(rankStmt, 1)});
            }
            sqlite3_reset(rankStmt);
            sqlite3_clear_bindings(rankStmt);
            for (const auto &[rowid, rank] : top) {
                bind(rowStmt, 1, ftsQuery);
                sqlite3_bind_int64(rowStmt, 2, rowid);
                if (sqlite3_step(rowStmt) == SQLITE_ROW) {
                    Hit hit;
                    hit.kind = kind;
                    hit.rank = rank;
                    hit.noteId = column(rowStmt, 0);
                    if (kind == Hit::Note) {
                        hit.title = column(rowStmt, 1);
                        hit.snippet = column(rowStmt, 2);
                    } else {
                        hit.path = column(rowStmt, 1);
                        hit.page = sqlite3_column_int(rowStmt, 2);
                        hit.snippet = column(rowStmt, 3);
                    }
                    batch.append(hit);
                }
                sqlite3_reset(rowStmt);
                sqlite3_clear_bindings(rowStmt);
            }
        };
        collect(m_noteRank, m_noteRow, Hit::Note);
        collect(m_pageRank, m_pageRow, Hit::Page);
        // Your own notes first when relevance is close: they're what you wrote.
        std::stable_sort(batch.begin(), batch.end(), [](const Hit &a, const Hit &b) {
            const double ra = a.kind == Hit::Note ? a.rank * 1.5 : a.rank;
            const double rb = b.kind == Hit::Note ? b.rank * 1.5 : b.rank;
            return ra < rb;
        });
        return batch;
    };

    auto appendUnique = [&](const QVector<Hit> &batch) {
        for (const Hit &candidate : batch) {
            if (hits.size() >= limit) break;
            bool duplicate = false;
            for (const Hit &existing : std::as_const(hits)) {
                if (existing.kind == candidate.kind && existing.noteId == candidate.noteId
                    && existing.path == candidate.path && existing.page == candidate.page) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) hits.append(candidate);
        }
    };

    // Exact phrase first, then only results containing every query word.
    // Never fill the list with unrelated matches that merely contain one
    // common word such as "in" or "a".
    const QString phrase = ftsPhraseQuery(text);
    if (!phrase.isEmpty()) appendUnique(runFts(phrase));
    if (hits.size() < limit) appendUnique(runFts(terms.join(QLatin1Char(' '))));
    if (hits.size() > limit) {
        hits.resize(limit);
    }
    return hits;
}
