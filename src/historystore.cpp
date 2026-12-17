#include "historystore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSet>
#include <QStringList>

#include <sqlite3.h>

#include <algorithm>

namespace {
const char *kSchema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
CREATE TABLE IF NOT EXISTS history_blobs(
    hash TEXT PRIMARY KEY,
    data BLOB NOT NULL,
    raw_size INTEGER NOT NULL,
    stored_size INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS history_entries(
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    kind TEXT NOT NULL,
    scope_id TEXT NOT NULL,
    parent_id INTEGER NOT NULL DEFAULT 0,
    created_ms INTEGER NOT NULL,
    summary TEXT NOT NULL,
    blob_hash TEXT NOT NULL,
    raw_size INTEGER NOT NULL,
    stored_size INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS history_scope ON history_entries(kind, scope_id, id);
CREATE TABLE IF NOT EXISTS history_cursors(
    kind TEXT NOT NULL,
    scope_id TEXT NOT NULL,
    current_id INTEGER NOT NULL DEFAULT -1,
    redo_stack TEXT NOT NULL DEFAULT '[]',
    PRIMARY KEY(kind, scope_id));
)SQL";

void bindText(sqlite3_stmt *stmt, int index, const QString &value)
{
    const QByteArray utf8 = value.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

QString columnText(sqlite3_stmt *stmt, int index)
{
    const char *data = reinterpret_cast<const char *>(sqlite3_column_text(stmt, index));
    return QString::fromUtf8(data ? data : "", sqlite3_column_bytes(stmt, index));
}

HistoryStore::Revision readRevision(sqlite3_stmt *stmt)
{
    HistoryStore::Revision revision;
    revision.id = sqlite3_column_int64(stmt, 0);
    revision.parentId = sqlite3_column_int64(stmt, 1);
    revision.created = QDateTime::fromMSecsSinceEpoch(sqlite3_column_int64(stmt, 2));
    revision.summary = columnText(stmt, 3);
    revision.blobHash = columnText(stmt, 4);
    revision.rawSize = sqlite3_column_int64(stmt, 5);
    revision.storedSize = sqlite3_column_int64(stmt, 6);
    return revision;
}

const char *kRevisionColumns =
    "id, parent_id, created_ms, summary, blob_hash, raw_size, stored_size";
} // namespace

HistoryStore::HistoryStore(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_path(databasePath)
{
}

HistoryStore::~HistoryStore()
{
    if (m_db) {
        sqlite3_wal_checkpoint_v2(m_db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool HistoryStore::open(QString *error)
{
    if (m_db) return true;
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    if (sqlite3_open_v2(m_path.toUtf8().constData(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        if (m_db) sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(m_db, 2000);
    char *err = nullptr;
    if (sqlite3_exec(m_db, kSchema, nullptr, nullptr, &err) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(err ? err : "Could not create history schema");
        sqlite3_free(err);
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

bool HistoryStore::hasAny(const QString &kind, const QString &scopeId) const
{
    if (!m_db) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT 1 FROM history_entries WHERE kind=?1 AND scope_id=?2 LIMIT 1", -1, &stmt, nullptr);
    if (!stmt) return false;
    bindText(stmt, 1, kind);
    bindText(stmt, 2, scopeId);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

QVector<HistoryStore::Revision> HistoryStore::revisions(const QString &kind,
                                                        const QString &scopeId) const
{
    QVector<Revision> out;
    if (!m_db) return out;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kRevisionColumns
        + QByteArrayLiteral(" FROM history_entries WHERE kind=?1 AND scope_id=?2 ORDER BY id ASC");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return out;
    bindText(stmt, 1, kind);
    bindText(stmt, 2, scopeId);
    while (sqlite3_step(stmt) == SQLITE_ROW) out.append(readRevision(stmt));
    sqlite3_finalize(stmt);
    return out;
}

HistoryStore::Revision HistoryStore::revision(const QString &kind, const QString &scopeId,
                                              qint64 id) const
{
    Revision out;
    if (!m_db || id < 0) return out;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kRevisionColumns
        + QByteArrayLiteral(" FROM history_entries WHERE id=?1 AND kind=?2 AND scope_id=?3");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return out;
    sqlite3_bind_int64(stmt, 1, id);
    bindText(stmt, 2, kind);
    bindText(stmt, 3, scopeId);
    if (sqlite3_step(stmt) == SQLITE_ROW) out = readRevision(stmt);
    sqlite3_finalize(stmt);
    return out;
}

QByteArray HistoryStore::snapshot(const Revision &revision) const
{
    if (!m_db || revision.blobHash.isEmpty()) return {};
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT data FROM history_blobs WHERE hash=?1", -1, &stmt, nullptr);
    if (!stmt) return {};
    bindText(stmt, 1, revision.blobHash);
    QByteArray stored;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const void *data = sqlite3_column_blob(stmt, 0);
        const int size = sqlite3_column_bytes(stmt, 0);
        if (data && size > 0) stored = QByteArray(static_cast<const char *>(data), size);
    }
    sqlite3_finalize(stmt);
    if (stored.isEmpty()) return {};
    return qUncompress(stored);
}

HistoryStore::Cursor HistoryStore::loadCursor(const QString &kind, const QString &scopeId) const
{
    Cursor cursor;
    if (!m_db) return cursor;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT current_id, redo_stack FROM history_cursors WHERE kind=?1 AND scope_id=?2",
        -1, &stmt, nullptr);
    if (!stmt) return cursor;
    bindText(stmt, 1, kind);
    bindText(stmt, 2, scopeId);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        cursor.currentId = sqlite3_column_int64(stmt, 0);
        const char *data = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 1));
        const QByteArray json(data ? data : "[]", sqlite3_column_bytes(stmt, 1));
        cursor.redoStack = decodeRedo(json);
    }
    sqlite3_finalize(stmt);
    return cursor;
}

QByteArray HistoryStore::encodeRedo(const QVector<qint64> &stack)
{
    QJsonArray array;
    for (qint64 id : stack) array.append(QString::number(id));
    return QJsonDocument(array).toJson(QJsonDocument::Compact);
}

QVector<qint64> HistoryStore::decodeRedo(const QByteArray &json)
{
    QVector<qint64> stack;
    const QJsonArray array = QJsonDocument::fromJson(json).array();
    for (const QJsonValue &value : array) {
        bool ok = false;
        const qint64 id = value.toString().toLongLong(&ok);
        if (ok) stack.append(id);
    }
    return stack;
}

bool HistoryStore::saveCursor(const QString &kind, const QString &scopeId, const Cursor &cursor)
{
    if (!m_db) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR REPLACE INTO history_cursors(kind, scope_id, current_id, redo_stack) "
        "VALUES (?1, ?2, ?3, ?4)", -1, &stmt, nullptr);
    if (!stmt) return false;
    bindText(stmt, 1, kind);
    bindText(stmt, 2, scopeId);
    sqlite3_bind_int64(stmt, 3, cursor.currentId);
    bindText(stmt, 4, QString::fromUtf8(encodeRedo(cursor.redoStack)));
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool HistoryStore::entryExists(qint64 id) const
{
    if (!m_db || id <= 0) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT 1 FROM history_entries WHERE id=?1", -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_int64(stmt, 1, id);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

qint64 HistoryStore::parentOf(qint64 id) const
{
    if (!m_db) return 0;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT parent_id FROM history_entries WHERE id=?1", -1, &stmt, nullptr);
    if (!stmt) return 0;
    sqlite3_bind_int64(stmt, 1, id);
    qint64 parent = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) parent = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return parent;
}

qint64 HistoryStore::currentId(const QString &kind, const QString &scopeId) const
{
    return loadCursor(kind, scopeId).currentId;
}

HistoryStore::Revision HistoryStore::currentRevision(const QString &kind, const QString &scopeId) const
{
    const qint64 id = currentId(kind, scopeId);
    return id > 0 ? revision(kind, scopeId, id) : Revision();
}

QByteArray HistoryStore::currentSnapshot(const QString &kind, const QString &scopeId) const
{
    const Revision current = currentRevision(kind, scopeId);
    return current.id > 0 ? snapshot(current) : QByteArray();
}

bool HistoryStore::canUndo(const QString &kind, const QString &scopeId) const
{
    const Cursor cursor = loadCursor(kind, scopeId);
    if (cursor.currentId <= 0) return false;
    const qint64 parent = parentOf(cursor.currentId);
    return parent > 0 && entryExists(parent);
}

bool HistoryStore::canRedo(const QString &kind, const QString &scopeId) const
{
    const Cursor cursor = loadCursor(kind, scopeId);
    for (qint64 id : cursor.redoStack) {
        if (entryExists(id)) return true;
    }
    return false;
}

qint64 HistoryStore::record(const QString &kind, const QString &scopeId,
                            const QByteArray &snapshotJson, const QString &summary)
{
    if (!m_db || kind.isEmpty() || scopeId.isEmpty() || snapshotJson.isEmpty()) return -1;
    Cursor cursor = loadCursor(kind, scopeId);
    if (cursor.currentId > 0) {
        const Revision current = revision(kind, scopeId, cursor.currentId);
        if (current.id > 0 && snapshot(current) == snapshotJson) return current.id;
    }
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(snapshotJson, QCryptographicHash::Sha256).toHex());
    const QByteArray compressed = qCompress(snapshotJson, 6);
    const bool first = !hasAny(kind, scopeId);
    const QString cleanSummary = summary.trimmed().isEmpty()
        ? (first ? QStringLiteral("Initial state") : QStringLiteral("Edited"))
        : summary.trimmed();
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return -1;
    bool ok = true;
    {
        sqlite3_stmt *blob = nullptr;
        sqlite3_prepare_v2(m_db,
            "INSERT OR IGNORE INTO history_blobs(hash, data, raw_size, stored_size) "
            "VALUES (?1, ?2, ?3, ?4)", -1, &blob, nullptr);
        if (!blob) ok = false;
        else {
            bindText(blob, 1, hash);
            sqlite3_bind_blob(blob, 2, compressed.constData(), int(compressed.size()),
                              SQLITE_TRANSIENT);
            sqlite3_bind_int64(blob, 3, snapshotJson.size());
            sqlite3_bind_int64(blob, 4, compressed.size());
            ok = sqlite3_step(blob) == SQLITE_DONE;
            sqlite3_finalize(blob);
        }
    }
    qint64 newId = -1;
    if (ok) {
        sqlite3_stmt *entry = nullptr;
        sqlite3_prepare_v2(m_db,
            "INSERT INTO history_entries(kind, scope_id, parent_id, created_ms, summary, "
            "blob_hash, raw_size, stored_size) VALUES (?1,?2,?3,?4,?5,?6,?7,?8)",
            -1, &entry, nullptr);
        if (!entry) ok = false;
        else {
            bindText(entry, 1, kind);
            bindText(entry, 2, scopeId);
            sqlite3_bind_int64(entry, 3, cursor.currentId > 0 ? cursor.currentId : 0);
            sqlite3_bind_int64(entry, 4, QDateTime::currentMSecsSinceEpoch());
            bindText(entry, 5, cleanSummary);
            bindText(entry, 6, hash);
            sqlite3_bind_int64(entry, 7, snapshotJson.size());
            sqlite3_bind_int64(entry, 8, compressed.size());
            ok = sqlite3_step(entry) == SQLITE_DONE;
            sqlite3_finalize(entry);
            if (ok) newId = sqlite3_last_insert_rowid(m_db);
        }
    }
    if (ok) {
        cursor.currentId = newId;
        cursor.redoStack.clear();
        ok = saveCursor(kind, scopeId, cursor);
    }
    if (!ok) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return -1;
    }
    if (sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) return -1;
    emit changed();
    if (isLarge()) emit historyLarge(totalBytes(), m_limitBytes);
    return newId;
}

qint64 HistoryStore::restore(const QString &kind, const QString &scopeId, qint64 revisionId,
                             const QString &summary)
{
    const Revision source = revision(kind, scopeId, revisionId);
    if (source.id <= 0) return -1;
    const QByteArray bytes = snapshot(source);
    if (bytes.isEmpty()) return -1;
    const QString label = summary.trimmed().isEmpty()
        ? QStringLiteral("Restored revision from %1")
              .arg(source.created.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")))
        : summary.trimmed();
    return record(kind, scopeId, bytes, label);
}

bool HistoryStore::undo(const QString &kind, const QString &scopeId, qint64 *newCurrent)
{
    Cursor cursor = loadCursor(kind, scopeId);
    if (cursor.currentId <= 0) return false;
    const qint64 parent = parentOf(cursor.currentId);
    if (parent <= 0 || !entryExists(parent)) return false;
    cursor.redoStack.append(cursor.currentId);
    cursor.currentId = parent;
    if (!saveCursor(kind, scopeId, cursor)) return false;
    if (newCurrent) *newCurrent = parent;
    emit changed();
    return true;
}

bool HistoryStore::redo(const QString &kind, const QString &scopeId, qint64 *newCurrent)
{
    Cursor cursor = loadCursor(kind, scopeId);
    while (!cursor.redoStack.isEmpty()) {
        const qint64 next = cursor.redoStack.takeLast();
        if (!entryExists(next)) continue;
        cursor.currentId = next;
        if (!saveCursor(kind, scopeId, cursor)) return false;
        if (newCurrent) *newCurrent = next;
        emit changed();
        return true;
    }
    return false;
}

int HistoryStore::deleteBefore(const QDateTime &cutoff, const QString &kind,
                               const QString &scopeId)
{
    if (!m_db) return 0;
    const qint64 cutoffMs = cutoff.toMSecsSinceEpoch();
    QVector<qint64> ids;
    {
        QByteArray sql = QByteArrayLiteral(
            "SELECT id FROM history_entries WHERE created_ms < ?1");
        if (!kind.isEmpty()) sql += QByteArrayLiteral(" AND kind = ?3");
        if (!scopeId.isEmpty()) sql += QByteArrayLiteral(" AND scope_id = ?4");
        sql += QByteArrayLiteral(
            " AND id NOT IN (SELECT current_id FROM history_cursors WHERE current_id > 0)");
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
        if (!stmt) return 0;
        sqlite3_bind_int64(stmt, 1, cutoffMs);
        if (!kind.isEmpty()) bindText(stmt, 3, kind);
        if (!scopeId.isEmpty()) bindText(stmt, 4, scopeId);
        while (sqlite3_step(stmt) == SQLITE_ROW) ids.append(sqlite3_column_int64(stmt, 0));
        sqlite3_finalize(stmt);
    }
    if (ids.isEmpty()) return 0;
    QSet<qint64> doomed;
    for (qint64 id : ids) doomed.insert(id);

    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return 0;
    bool ok = true;
    for (qint64 id : ids) {
        sqlite3_stmt *detach = nullptr;
        sqlite3_prepare_v2(m_db, "UPDATE history_entries SET parent_id=0 WHERE parent_id=?1",
                           -1, &detach, nullptr);
        if (detach) {
            sqlite3_bind_int64(detach, 1, id);
            ok = ok && sqlite3_step(detach) == SQLITE_DONE;
            sqlite3_finalize(detach);
        }
        sqlite3_stmt *erase = nullptr;
        sqlite3_prepare_v2(m_db, "DELETE FROM history_entries WHERE id=?1", -1, &erase, nullptr);
        if (erase) {
            sqlite3_bind_int64(erase, 1, id);
            ok = ok && sqlite3_step(erase) == SQLITE_DONE;
            sqlite3_finalize(erase);
        }
    }
    // Filter redo stacks.
    if (ok) {
        sqlite3_stmt *cur = nullptr;
        sqlite3_prepare_v2(m_db, "SELECT kind, scope_id, redo_stack FROM history_cursors",
                           -1, &cur, nullptr);
        struct Update { QString kind, scopeId; QVector<qint64> stack; };
        QVector<Update> updates;
        while (cur && sqlite3_step(cur) == SQLITE_ROW) {
            const QString k = columnText(cur, 0);
            const QString s = columnText(cur, 1);
            const char *data = reinterpret_cast<const char *>(sqlite3_column_text(cur, 2));
            QVector<qint64> stack = decodeRedo(QByteArray(data ? data : "[]",
                                                           sqlite3_column_bytes(cur, 2)));
            QVector<qint64> filtered;
            for (qint64 id : stack) {
                if (!doomed.contains(id)) filtered.append(id);
            }
            if (filtered != stack) updates.append({k, s, filtered});
        }
        if (cur) sqlite3_finalize(cur);
        for (const Update &update : updates) {
            sqlite3_stmt *up = nullptr;
            sqlite3_prepare_v2(m_db,
                "UPDATE history_cursors SET redo_stack=?1 WHERE kind=?2 AND scope_id=?3",
                -1, &up, nullptr);
            if (!up) { ok = false; break; }
            bindText(up, 1, QString::fromUtf8(encodeRedo(update.stack)));
            bindText(up, 2, update.kind);
            bindText(up, 3, update.scopeId);
            ok = ok && sqlite3_step(up) == SQLITE_DONE;
            sqlite3_finalize(up);
        }
    }
    if (ok) {
        ok = sqlite3_exec(m_db,
            "DELETE FROM history_blobs WHERE hash NOT IN "
            "(SELECT DISTINCT blob_hash FROM history_entries)", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    if (!ok) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }
    sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    collectBlobs();
    emit changed();
    return int(ids.size());
}

int HistoryStore::deleteAll(const QString &kind, const QString &scopeId)
{
    if (!m_db) return 0;
    QByteArray where = QByteArrayLiteral("1=1");
    if (!kind.isEmpty()) where += QByteArrayLiteral(" AND kind = ?1");
    if (!scopeId.isEmpty()) where += QByteArrayLiteral(" AND scope_id = ?2");
    int count = 0;
    {
        sqlite3_stmt *stmt = nullptr;
        const QByteArray sql = QByteArrayLiteral("SELECT COUNT(*) FROM history_entries WHERE ") + where;
        sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
        if (!stmt) return 0;
        if (!kind.isEmpty()) bindText(stmt, 1, kind);
        if (!scopeId.isEmpty()) bindText(stmt, 2, scopeId);
        if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) return 0;
    bool ok = true;
    {
        QByteArray sql = QByteArrayLiteral("DELETE FROM history_entries WHERE ") + where;
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
        if (!stmt) ok = false;
        else {
            if (!kind.isEmpty()) bindText(stmt, 1, kind);
            if (!scopeId.isEmpty()) bindText(stmt, 2, scopeId);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
    }
    if (ok) {
        QByteArray sql = QByteArrayLiteral("DELETE FROM history_cursors WHERE ") + where;
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
        if (!stmt) ok = false;
        else {
            if (!kind.isEmpty()) bindText(stmt, 1, kind);
            if (!scopeId.isEmpty()) bindText(stmt, 2, scopeId);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
    }
    if (ok) {
        ok = sqlite3_exec(m_db,
            "DELETE FROM history_blobs WHERE hash NOT IN "
            "(SELECT DISTINCT blob_hash FROM history_entries)", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    if (!ok) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }
    sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
    collectBlobs();
    emit changed();
    return count;
}

void HistoryStore::collectBlobs()
{
    if (!m_db) return;
    sqlite3_exec(m_db,
        "DELETE FROM history_blobs WHERE hash NOT IN "
        "(SELECT DISTINCT blob_hash FROM history_entries)", nullptr, nullptr, nullptr);
}

void HistoryStore::enforceMetadata()
{
}

qint64 HistoryStore::totalBytes() const
{
    if (!m_db) return 0;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT COALESCE(SUM(stored_size), 0) FROM history_blobs",
                       -1, &stmt, nullptr);
    if (!stmt) return 0;
    qint64 bytes = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) bytes = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return bytes;
}

int HistoryStore::totalRevisions() const
{
    if (!m_db) return 0;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT COUNT(*) FROM history_entries", -1, &stmt, nullptr);
    if (!stmt) return 0;
    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return count;
}
