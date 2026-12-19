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
    void flush(); // tests only

signals:
    void progress(const QString &path, int page, int pages);
    void pageReady(const QString &path, const QByteArray &docSha, int page);
    void finished(const QString &path, const QByteArray &docSha);
    void skipped(const QString &path, const QByteArray &docSha);

private:
    class Worker;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
};
