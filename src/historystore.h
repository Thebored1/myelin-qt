#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QVector>

struct sqlite3;

// Persistent local revision history shared by notes, canvas works and PDF
// marks. Snapshots are content-addressed, zlib-compressed JSON blobs; entries
// form parent/child revision trees per scope, and cursors keep undo/redo and
// the current revision across restarts.
class HistoryStore : public QObject
{
    Q_OBJECT
public:
    struct Revision
    {
        qint64 id = -1;
        qint64 parentId = 0;
        QDateTime created;
        QString summary;
        QString blobHash;
        qint64 rawSize = 0;
        qint64 storedSize = 0;
    };

    explicit HistoryStore(const QString &databasePath, QObject *parent = nullptr);
    ~HistoryStore() override;

    bool open(QString *error = nullptr);
    bool isOpen() const { return m_db != nullptr; }
    QString databasePath() const { return m_path; }

    // kinds: "note", "canvas", "marks"; scope id: note id, canvas id, doc sha hex.
    bool hasAny(const QString &kind, const QString &scopeId) const;
    QVector<Revision> revisions(const QString &kind, const QString &scopeId) const;
    Revision revision(const QString &kind, const QString &scopeId, qint64 id) const;
    QByteArray snapshot(const Revision &revision) const;

    qint64 currentId(const QString &kind, const QString &scopeId) const;
    Revision currentRevision(const QString &kind, const QString &scopeId) const;
    QByteArray currentSnapshot(const QString &kind, const QString &scopeId) const;
    bool canUndo(const QString &kind, const QString &scopeId) const;
    bool canRedo(const QString &kind, const QString &scopeId) const;

    // Stores a new state as a child of the current revision and moves the
    // cursor there. Identical states are deduplicated and return current id.
    qint64 record(const QString &kind, const QString &scopeId, const QByteArray &snapshotJson,
                  const QString &summary);
    // Non-destructive restore: records the selected revision's snapshot as a
    // new child of the current revision and returns the new revision id.
    qint64 restore(const QString &kind, const QString &scopeId, qint64 revisionId,
                   const QString &summary = {});
    bool undo(const QString &kind, const QString &scopeId, qint64 *newCurrent = nullptr);
    bool redo(const QString &kind, const QString &scopeId, qint64 *newCurrent = nullptr);

    // Deletion is explicit user action; a current revision is always kept so
    // live surfaces keep a valid cursor. Empty kind/scope means all scopes.
    int deleteBefore(const QDateTime &cutoff, const QString &kind = {},
                     const QString &scopeId = {});
    int deleteAll(const QString &kind = {}, const QString &scopeId = {});

    qint64 totalBytes() const; // compressed snapshot bytes currently stored
    int totalRevisions() const;
    qint64 limitBytes() const { return m_limitBytes; }
    void setLimitBytes(qint64 bytes) { m_limitBytes = qMax<qint64>(1, bytes); }
    bool isLarge() const { return totalBytes() >= m_limitBytes; }

signals:
    void changed();
    void historyLarge(qint64 bytes, qint64 limit);

private:
    struct Cursor
    {
        qint64 currentId = -1;
        QVector<qint64> redoStack;
    };
    Cursor loadCursor(const QString &kind, const QString &scopeId) const;
    bool saveCursor(const QString &kind, const QString &scopeId, const Cursor &cursor);
    bool entryExists(qint64 id) const;
    qint64 parentOf(qint64 id) const;
    static QByteArray encodeRedo(const QVector<qint64> &stack);
    static QVector<qint64> decodeRedo(const QByteArray &json);
    void collectBlobs();
    void enforceMetadata();

    QString m_path;
    sqlite3 *m_db = nullptr;
    qint64 m_limitBytes = 50LL * 1024 * 1024;
};
