#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

class QThread;

// Background OCR scheduler. One low-priority worker walks document pages and
// fills OcrCache (only pages without a usable native text layer). Nothing on
// the GUI, FTS writer or paragraph index waits for it; they consume cached
// pages and are re-triggered when a document finishes.
class OcrIndex : public QObject
{
    Q_OBJECT
public:
    explicit OcrIndex(QObject *parent = nullptr);
    ~OcrIndex() override;

    // Queue a source file. Duplicate requests while queued/running are
    // ignored; paths are hashed on the worker, never on the GUI thread.
    void request(const QString &path);
    // Counts the cached documents and pages on the worker (the query never
    // runs on the GUI thread); answers with statsReady.
    void requestStats();
    void flush(); // tests only

signals:
    void progress(const QString &path, int page, int pages);
    void pageReady(const QString &path, const QByteArray &docSha, int page);
    // Every requested file finishes, also one that failed or was deleted while
    // queued (docSha is then empty). `changed` is false when every page was
    // already cached: the usual case at startup, with nothing to re-index.
    void finished(const QString &path, const QByteArray &docSha, bool changed);
    void statsReady(int documents, int pages);
    void skipped(const QString &path, const QByteArray &docSha);

private:
    class Worker;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
};
