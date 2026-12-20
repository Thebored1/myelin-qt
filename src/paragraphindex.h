#pragma once

#include "modelmanifest.h"

#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

class QThread;

// A paragraph that best matches a vague query. The offsets are page-local,
// exactly like an Anchor, so activating a hit can highlight the original
// text with QPdfSelection and pin it as a citation.
struct ParagraphHit
{
    QString noteId;
    QString path;
    int page = 0;
    int start = 0;
    int end = 0;
    QString text;
    QByteArray blockId;   // the content-addressed block this hit is
    bool ocrDerived = false; // block recipe is derived OCR, not native text
    float score = 0.0f;
};

enum class ParagraphStatus
{
    Unavailable, // no model or runtime found / hash mismatch
    Starting,    // checking the model and starting llama-server
    Indexing,    // extracting and embedding paragraphs
    Ready,
    Error,
};

// Offline "find the paragraph I vaguely remember".
//
// All expensive work happens on a worker thread: PDF text extraction, the
// local llama-server process, embedding batches and SQLite writes. The GUI
// only posts queries and receives at most a few hits; a query never blocks
// typing or painting. Paragraph vectors live in the same SQLite folder as
// the FTS index, keyed by note + path + size + mtime + model hash.
class ParagraphIndex : public QObject
{
    Q_OBJECT
public:
    explicit ParagraphIndex(const QString &databasePath, bool useGpu = true,
                            QObject *parent = nullptr);
    ~ParagraphIndex() override;
    // Switch the local model between GPU and CPU. An already running server
    // is stopped and restarted with the new offload setting on next use.
    void setUseGpu(bool useGpu);
    bool useGpu() const { return m_useGpu; }

    // Queue a source for indexing. No-op when size, mtime and model hash are
    // unchanged and the paragraph rows are already present.
    void indexSource(const QString &noteId, const QString &path, bool force = false);
    void removeSource(const QString &noteId, const QString &path);
    void removeNote(const QString &noteId);

    // Embed the query and rank paragraphs on the worker. The callback runs on
    // `receiver`'s thread only for the latest generation. Deburr/debounce in
    // the UI; this layer does not rate-limit.
    using Callback = std::function<void(quint64 generation,
                                        const QVector<ParagraphHit> &hits,
                                        const QString &error)>;
    // noteFilter, when non-empty, restricts ranking to paragraphs belonging
    // to that note (citation mode). Empty searches the whole library.
    quint64 searchAsync(const QString &query, int limit, QObject *receiver, Callback done,
                        const QString &noteFilter = {});

    // Blocking variants for tests/benchmarks. Search returns an error string
    // instead of hits when the model is unavailable.
    QVector<ParagraphHit> search(const QString &query, int limit = 3, QString *error = nullptr,
                                 const QString &noteFilter = {});
    void flush(); // waits for queued index writes

    ParagraphStatus status() const { return m_status; }
    QString statusMessage() const { return m_statusMessage; }
    bool ready() const { return m_status == ParagraphStatus::Ready; }
    static const ModelManifest &manifest() { return ModelManifest::load(); }

signals:
    void statusChanged(ParagraphStatus status, const QString &message, int done, int total);

private:
    class Worker;
    void publishStatus(ParagraphStatus status, const QString &message, int done = 0, int total = 0);

    // Shared with queued callbacks so they never dereference a destroyed
    // ParagraphIndex; generation and lifetime are both lock-free atomics.
    struct SharedState
    {
        std::atomic<quint64> generation{0};
        std::atomic<bool> alive{true};
    };
    std::shared_ptr<SharedState> m_state;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
    bool m_useGpu = true;
    ParagraphStatus m_status = ParagraphStatus::Unavailable;
    QString m_statusMessage;
};