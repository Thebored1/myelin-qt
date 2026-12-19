#pragma once

#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

struct sqlite3;
struct sqlite3_stmt;
class QThread;

// Full-text search over notes and the text of their attached PDFs, using
// SQLite FTS5 (BM25 ranking, prefix indexes, diacritic-insensitive tokens).
//
// Performance layout:
//  - All writes (note text, PDF page text) happen on a worker thread with its
//    own connection, so indexing never blocks typing or painting.
//  - The GUI thread only runs read queries (a few ms); WAL mode lets reads
//    proceed while the worker writes.
//  - PDFs are re-indexed only when their size or mtime changes.
class SearchIndex : public QObject
{
    Q_OBJECT
public:
    struct Hit
    {
        enum Kind { Note, Page } kind = Note;
        QString noteId;
        QString path;    // Page hits: the source document
        int page = -1;   // Page hits: 0-based
        QString title;   // Note title (Note hits)
        QString snippet; // with \x02 … \x03 around matched terms
        double rank = 0; // BM25 (lower is better)
    };

    explicit SearchIndex(const QString &databasePath, QObject *parent = nullptr);
    ~SearchIndex() override;

    // Queue writes to the worker (non-blocking).
    void indexNote(const QString &noteId, const QString &title, const QString &body);
    void removeNote(const QString &noteId);
    void indexSource(const QString &noteId, const QString &path, bool force = false);
    // Write one OCR page as soon as it is ready (progressive search while a
    // long scan is still being recognized). The final full indexSource pass
    // reindexes and marks the source complete.
    void indexPage(const QString &noteId, const QString &path, int page, const QString &text);
    void removeSource(const QString &noteId, const QString &path);

    // Ranked search on the reader thread; latest request wins. Starting a new
    // search interrupts the one still running (sqlite3_interrupt), and the
    // callback runs on `receiver`'s thread only for the latest generation.
    // The GUI thread never waits on a query.
    using Callback = std::function<void(quint64 generation, const QVector<Hit> &hits)>;
    quint64 searchAsync(const QString &text, int limit, QObject *receiver, Callback done);
    quint64 latestGeneration() const { return m_state->generation.load(); }

    // Blocking variant (tests/benchmarks).
    QVector<Hit> search(const QString &text, int limit = 30);

    // Blocks until every queued write has finished. For tests/benchmarks.
    void flush();

    // Turns free text into a safe FTS5 query: every word becomes a quoted
    // prefix term, ANDed. Never passes user syntax through. Words shorter
    // than 2 characters are ignored.
    static QString toFtsQuery(const QString &text);

signals:
    // Text extraction of a changed source (pages read so far); finished
    // once the rows are written or the source is skipped.
    void sourceProgress(const QString &path, int done, int total);
    void sourceFinished(const QString &path);

private:
    QVector<Hit> runQuery(const QString &text, int limit) const; // reader thread only

    class Worker;
    // Shared with queued callbacks so a callback can never touch a destroyed
    // SearchIndex, and stale generations are rejected without a lock.
    struct SharedState
    {
        std::atomic<quint64> generation{0};
        std::atomic<bool> alive{true};
    };
    std::shared_ptr<SharedState> m_state;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
    QThread *m_readerThread = nullptr;
    QObject *m_reader = nullptr;          // context object living on the reader thread
    sqlite3 *m_db = nullptr; // read connection, used only on the reader thread
    // Two steps per table: rank (rowid + bm25 only), then snippet for the
    // few rows shown, looked up by rowid.
    mutable sqlite3_stmt *m_noteRank = nullptr;
    mutable sqlite3_stmt *m_noteRow = nullptr;
    mutable sqlite3_stmt *m_pageRank = nullptr;
    mutable sqlite3_stmt *m_pageRow = nullptr;
};
