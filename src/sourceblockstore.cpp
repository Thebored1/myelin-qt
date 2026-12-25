#include "sourceblock.h"

#include <QDir>
#include <QFileInfo>

#include <sqlite3.h>

namespace {

const char *kSchema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
CREATE TABLE IF NOT EXISTS documents(
    doc_sha TEXT PRIMARY KEY,
    page_count INTEGER NOT NULL,
    text_recipe_version INTEGER NOT NULL DEFAULT 1,
    visual_recipe_version INTEGER NOT NULL DEFAULT 1,
    ocr_recipe_version INTEGER NOT NULL DEFAULT 0,
    ocr_pending INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS blocks(
    block_id BLOB PRIMARY KEY,
    doc_sha TEXT NOT NULL,
    recipe TEXT NOT NULL,
    recipe_version INTEGER NOT NULL,
    page INTEGER NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL,
    text_start INTEGER NOT NULL, text_end INTEGER NOT NULL,
    text TEXT NOT NULL,
    order_index INTEGER NOT NULL,
    kind TEXT NOT NULL,
    visual_fingerprint BLOB);
CREATE INDEX IF NOT EXISTS blocks_doc_page
    ON blocks(doc_sha, recipe, recipe_version, page);
)SQL";

QString columnText(sqlite3_stmt *stmt, int index)
{
    return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, index)),
                             sqlite3_column_bytes(stmt, index));
}

void bindText(sqlite3_stmt *stmt, int index, const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

void bindSha(sqlite3_stmt *stmt, int index, const QByteArray &sha)
{
    sqlite3_bind_blob(stmt, index, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
}
} // namespace

SourceBlockStore::SourceBlockStore(const QString &databasePath)
    : m_path(databasePath)
{
}

SourceBlockStore::~SourceBlockStore()
{
    if (m_db) {
        sqlite3_close(m_db);
    }
}

bool SourceBlockStore::open(QString *error)
{
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    if (sqlite3_open_v2(m_path.toUtf8().constData(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(m_db, 2000);
    if (sqlite3_exec(m_db, kSchema, nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    // Added before the store was schema-versioned; fail harmlessly if present.
    sqlite3_exec(m_db, "ALTER TABLE blocks ADD COLUMN display_spaces BLOB", nullptr, nullptr, nullptr);
    sqlite3_exec(m_db, "ALTER TABLE documents ADD COLUMN ocr_recipe_version INTEGER NOT NULL DEFAULT 0",
                 nullptr, nullptr, nullptr);
    sqlite3_exec(m_db, "ALTER TABLE documents ADD COLUMN ocr_pending INTEGER NOT NULL DEFAULT 0",
                 nullptr, nullptr, nullptr);
    if (!migrate(error)) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

int SourceBlockStore::schemaVersion() const
{
    if (!m_db) return -1;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "PRAGMA user_version", -1, &stmt, nullptr);
    int version = -1;
    if (stmt && sqlite3_step(stmt) == SQLITE_ROW) version = sqlite3_column_int(stmt, 0);
    if (stmt) sqlite3_finalize(stmt);
    return version;
}

bool SourceBlockStore::migrate(QString *error)
{
    // Pure N -> N+1 steps, each in its own transaction with its version bump.
    const int version = schemaVersion();
    if (version < 0 || version > kSchemaVersion) {
        if (error) {
            *error = QStringLiteral("Block store schema %1 is newer than this app (%2).")
                         .arg(version).arg(kSchemaVersion);
        }
        return false;
    }
    if (version < 1) {
        // 0 -> 1: the active set is the exact block list of the latest
        // extraction ("live"), not every row whose recipe version matches.
        // Rows that matched the old rule start live so nothing disappears;
        // the OCR recipe bump re-extracts documents and drops stale rows.
        const char *step = R"SQL(
BEGIN IMMEDIATE;
ALTER TABLE blocks ADD COLUMN live INTEGER NOT NULL DEFAULT 0;
UPDATE blocks SET live = 1 WHERE EXISTS (SELECT 1 FROM documents d
    WHERE d.doc_sha = blocks.doc_sha
      AND ((blocks.recipe = 'text' AND blocks.recipe_version = d.text_recipe_version)
        OR (blocks.recipe = 'visual' AND blocks.recipe_version = d.visual_recipe_version)
        OR (blocks.recipe = 'ocr' AND blocks.recipe_version = d.ocr_recipe_version)));
CREATE INDEX IF NOT EXISTS blocks_live ON blocks(doc_sha, live, page, order_index);
PRAGMA user_version = 1;
COMMIT;
)SQL";
        if (sqlite3_exec(m_db, step, nullptr, nullptr, nullptr) != SQLITE_OK) {
            if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
            sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
            return false;
        }
    }
    return true;
}

bool SourceBlockStore::ensureDocument(const QByteArray &docSha, int pageCount)
{
    if (!m_db) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR IGNORE INTO documents(doc_sha, page_count) VALUES (?1, ?2)", -1,
        &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, docSha);
    sqlite3_bind_int(stmt, 2, pageCount);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return true;
}

namespace {

bool insertBlocks(sqlite3 *db, const QByteArray &docSha, const QString &recipe, quint32 version,
                  const QVector<SourceBlock> &blocks)
{
    sqlite3_stmt *insert = nullptr;
    // The new extraction is the live set: earlier rows of this recipe stop
    // being live (they stay readable for anchors until pruned), and a row
    // the extraction produces again takes its current order and kind.
    sqlite3_stmt *retire = nullptr;
    sqlite3_prepare_v2(db, "UPDATE blocks SET live = 0 WHERE doc_sha = ?1 AND recipe = ?2 AND live = 1",
                       -1, &retire, nullptr);
    if (!retire) return false;
    bindSha(retire, 1, docSha);
    bindText(retire, 2, recipe);
    const bool retired = sqlite3_step(retire) == SQLITE_DONE;
    sqlite3_finalize(retire);
    if (!retired) return false;
    sqlite3_prepare_v2(db,
        "INSERT INTO blocks(block_id, doc_sha, recipe, recipe_version, page, "
        "x, y, w, h, text_start, text_end, text, order_index, kind, visual_fingerprint, "
        "display_spaces, live) VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,1) "
        "ON CONFLICT(block_id) DO UPDATE SET live = 1, order_index = excluded.order_index, "
        "kind = excluded.kind", -1,
        &insert, nullptr);
    if (!insert) return false;
    bool ok = true;
    for (const SourceBlock &block : blocks) {
        if (block.recipe != recipe) continue;
        bindSha(insert, 1, block.id);
        bindSha(insert, 2, docSha);
        bindText(insert, 3, recipe);
        sqlite3_bind_int(insert, 4, int(version));
        sqlite3_bind_int(insert, 5, block.page);
        sqlite3_bind_double(insert, 6, block.box.x());
        sqlite3_bind_double(insert, 7, block.box.y());
        sqlite3_bind_double(insert, 8, block.box.width());
        sqlite3_bind_double(insert, 9, block.box.height());
        sqlite3_bind_int(insert, 10, block.textStart);
        sqlite3_bind_int(insert, 11, block.textEnd);
        bindText(insert, 12, block.text);
        sqlite3_bind_int(insert, 13, block.order);
        bindText(insert, 14, block.kind);
        sqlite3_bind_blob(insert, 15, block.visualFingerprint.constData(),
                          int(block.visualFingerprint.size()), SQLITE_TRANSIENT);
        if (!block.displaySpaces.isEmpty()) {
            sqlite3_bind_blob(insert, 16, block.displaySpaces.constData(),
                              int(block.displaySpaces.size() * sizeof(int)), SQLITE_TRANSIENT);
        }
        if (sqlite3_step(insert) != SQLITE_DONE) ok = false;
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
    }
    sqlite3_finalize(insert);
    return ok;
}

bool setVersion(sqlite3 *db, const QByteArray &docSha, const QString &recipe, quint32 version)
{
    const char *column = recipe == QLatin1String("visual") ? "visual_recipe_version"
                       : recipe == QLatin1String("ocr") ? "ocr_recipe_version"
                                                        : "text_recipe_version";
    const QByteArray update = QByteArrayLiteral("UPDATE documents SET ") + column
        + QByteArrayLiteral(" = ?1 WHERE doc_sha = ?2");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(db, update.constData(), -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_int(stmt, 1, int(version));
    bindSha(stmt, 2, docSha);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

} // namespace

bool SourceBlockStore::ingest(const QByteArray &docSha, const QString &recipe,
                              quint32 version, const QVector<SourceBlock> &blocks,
                              QString *error)
{
    QVector<SourceBlock> tagged = blocks;
    for (SourceBlock &block : tagged) block.recipe = recipe;
    return ingestAll(docSha, tagged, {{recipe, version}}, error);
}

bool SourceBlockStore::ingestAll(const QByteArray &docSha, const QVector<SourceBlock> &blocks,
                                 const QVector<QPair<QString, quint32>> &versions,
                                 QString *error, bool ocrPending)
{
    if (!m_db) return false;
    // One transaction: the new blocks and the version flip that makes them
    // active become visible together; readers never see two active sets.
    // Same bytes + same versions = INSERT OR IGNORE: no ID churn.
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    bool ok = ensureDocument(docSha, 0);
    for (const auto &[recipe, version] : versions) {
        ok = ok && insertBlocks(m_db, docSha, recipe, version, blocks)
            && setVersion(m_db, docSha, recipe, version);
    }
    if (ok) {
        sqlite3_stmt *pending = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "UPDATE documents SET ocr_pending = ?1 WHERE doc_sha = ?2", -1,
                &pending, nullptr) == SQLITE_OK && pending) {
            sqlite3_bind_int(pending, 1, ocrPending ? 1 : 0);
            bindSha(pending, 2, docSha);
            ok = sqlite3_step(pending) == SQLITE_DONE;
            sqlite3_finalize(pending);
        }
    }
    if (!ok || sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

namespace {

quint32 documentVersion(sqlite3 *db, const QByteArray &docSha, const QString &recipe)
{
    if (!db) return 0;
    const char *column = recipe == QLatin1String("visual") ? "visual_recipe_version"
                       : recipe == QLatin1String("ocr") ? "ocr_recipe_version"
                                                        : "text_recipe_version";
    const QByteArray sql = QByteArrayLiteral("SELECT ") + column
        + QByteArrayLiteral(" FROM documents WHERE doc_sha = ?1");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(db, sql.constData(), -1, &stmt, nullptr);
    quint32 version = 0;
    if (stmt) {
        bindSha(stmt, 1, docSha);
        if (sqlite3_step(stmt) == SQLITE_ROW) version = quint32(sqlite3_column_int(stmt, 0));
        sqlite3_finalize(stmt);
    }
    return version;
}

SourceBlock readBlock(sqlite3_stmt *stmt)
{
    SourceBlock block;
    const void *id = sqlite3_column_blob(stmt, 0);
    const int idSize = sqlite3_column_bytes(stmt, 0);
    if (id && idSize == 32) block.id = QByteArray(static_cast<const char *>(id), idSize);
    block.docSha256 = QByteArray(
        static_cast<const char *>(sqlite3_column_blob(stmt, 1)),
        sqlite3_column_bytes(stmt, 1));
    block.recipe = columnText(stmt, 2);
    block.recipeVersion = quint32(sqlite3_column_int(stmt, 3));
    block.page = sqlite3_column_int(stmt, 4);
    block.box = QRectF(sqlite3_column_double(stmt, 5), sqlite3_column_double(stmt, 6),
                       sqlite3_column_double(stmt, 7), sqlite3_column_double(stmt, 8));
    block.textStart = sqlite3_column_int(stmt, 9);
    block.textEnd = sqlite3_column_int(stmt, 10);
    block.text = columnText(stmt, 11);
    block.order = sqlite3_column_int(stmt, 12);
    block.kind = columnText(stmt, 13);
    block.visualFingerprint = QByteArray(
        static_cast<const char *>(sqlite3_column_blob(stmt, 14)),
        sqlite3_column_bytes(stmt, 14));
    const int spaces = sqlite3_column_bytes(stmt, 15) / int(sizeof(int));
    if (spaces > 0) {
        const int *data = static_cast<const int *>(sqlite3_column_blob(stmt, 15));
        block.displaySpaces = QVector<int>(data, data + spaces);
    }
    return block;
}

const char *kSelectColumns =
    "block_id, doc_sha, recipe, recipe_version, page, x, y, w, h, text_start, text_end, "
    "text, order_index, kind, visual_fingerprint, display_spaces";

} // namespace

bool SourceBlockStore::hasActive(const QByteArray &docSha, const QString &recipe) const
{
    if (!m_db) return false;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT 1 FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 AND live=1 LIMIT 1",
        -1, &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

bool SourceBlockStore::isCurrent(const QByteArray &docSha) const
{
    if (!m_db) return false;
    {
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(m_db, "SELECT ocr_pending FROM documents WHERE doc_sha = ?1",
                           -1, &stmt, nullptr);
        bool pending = false;
        if (stmt) {
            bindSha(stmt, 1, docSha);
            if (sqlite3_step(stmt) == SQLITE_ROW) pending = sqlite3_column_int(stmt, 0) != 0;
            sqlite3_finalize(stmt);
        }
        if (pending) return false;
    }
    if (documentVersion(m_db, docSha, QStringLiteral("text")) != SourceBlockRules::kTextRecipeVersion
        || documentVersion(m_db, docSha, QStringLiteral("visual"))
               != SourceBlockRules::kVisualRecipeVersion) {
        return false;
    }
    const quint32 ocr = documentVersion(m_db, docSha, QStringLiteral("ocr"));
    if (ocr != 0 && ocr != SourceBlockRules::kOcrRecipeVersion) return false;
    return hasActive(docSha, QStringLiteral("text")) || hasActive(docSha, QStringLiteral("visual"))
        || hasActive(docSha, QStringLiteral("ocr"));
}

QVector<SourceBlock> SourceBlockStore::activeAll(const QByteArray &docSha) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND live=1 ORDER BY page, order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<SourceBlock> SourceBlockStore::activeBlocks(const QByteArray &docSha,
                                                     const QString &recipe) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return blocks;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 "
                            "AND live=1 ORDER BY page, order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<SourceBlock> SourceBlockStore::blocksForPage(const QByteArray &docSha,
                                                      const QString &recipe,
                                                      int page) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return blocks;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 "
                            "AND page=?4 AND live=1 ORDER BY order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    sqlite3_bind_int(stmt, 4, page);
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<QByteArray> SourceBlockStore::activeIds(const QByteArray &docSha) const
{
    QVector<QByteArray> ids;
    if (!m_db) return ids;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT block_id FROM blocks WHERE doc_sha = ?1 AND live = 1",
        -1, &stmt, nullptr);
    if (!stmt) return ids;
    bindSha(stmt, 1, docSha);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        ids.append(QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
                              sqlite3_column_bytes(stmt, 0)));
    }
    sqlite3_finalize(stmt);
    return ids;
}

bool SourceBlockStore::assign(BlockAssignment &a) const
{
    if (!m_db || a.text.isEmpty() || a.end <= a.start) return false;
    for (const SourceBlock &block : blocksForPage(a.docSha, QStringLiteral("text"), a.page)) {
        if (a.start < block.textStart || a.end > block.textEnd) continue;
        const int s = a.start - block.textStart;
        const int e = a.end - block.textStart;
        if (QStringView(block.text).mid(s, e - s) != a.text) return false;
        a.blockId = block.id;
        a.blockStart = s;
        a.blockEnd = e;
        return true;
    }
    return false;
}

bool SourceBlockStore::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed,
                                            QString *error)
{
    if (!m_db) {
        if (error) *error = QStringLiteral("Block store is not open.");
        return false;
    }
    const auto fail = [&] {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    };
    if (sqlite3_exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_block_docs(sha BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE;"
            "DELETE FROM keep_block_docs;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    sqlite3_stmt *insert = nullptr;
    if (sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_block_docs(sha) VALUES (?1)",
                           -1, &insert, nullptr) != SQLITE_OK) {
        return fail();
    }
    for (const QByteArray &sha : keep) {
        sqlite3_bind_blob(insert, 1, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(insert) != SQLITE_DONE) {
            sqlite3_finalize(insert);
            return fail();
        }
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
    }
    sqlite3_finalize(insert);
    const int beforeChanges = sqlite3_total_changes(m_db);
    if (sqlite3_exec(m_db,
            "DELETE FROM blocks WHERE doc_sha NOT IN (SELECT sha FROM keep_block_docs);",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    const int deleted = sqlite3_total_changes(m_db) - beforeChanges;
    if (sqlite3_exec(m_db,
            "DELETE FROM documents WHERE doc_sha NOT IN (SELECT sha FROM keep_block_docs);",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    if (sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_block_docs;", nullptr, nullptr, nullptr)
        != SQLITE_OK) {
        return fail();
    }
    if (removed) *removed = deleted;
    return true;
}

int SourceBlockStore::pruneSuperseded(const QSet<QByteArray> &referenced, QString *error)
{
    if (!m_db) return -1;
    const auto fail = [&] {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return -1;
    };
    // One transaction: the keep-set and the delete see the same versions.
    if (sqlite3_exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_blocks(id BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE; DELETE FROM keep_blocks;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    sqlite3_stmt *insert = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_blocks(id) VALUES (?1)", -1, &insert, nullptr);
    if (!insert) return fail();
    for (const QByteArray &id : referenced) {
        sqlite3_bind_blob(insert, 1, id.constData(), int(id.size()), SQLITE_STATIC);
        sqlite3_step(insert);
        sqlite3_reset(insert);
    }
    sqlite3_finalize(insert);
    if (sqlite3_exec(m_db,
            "DELETE FROM blocks WHERE live = 0 AND block_id NOT IN (SELECT id FROM keep_blocks)",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    const int deleted = sqlite3_changes(m_db);
    if (sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_blocks;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    return deleted;
}

void SourceBlockStore::compact(sqlite3 *db)
{
    if (!db) return;
    const auto pragmaInt = [db](const char *sql) {
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        qint64 value = 0;
        if (stmt && sqlite3_step(stmt) == SQLITE_ROW) value = sqlite3_column_int64(stmt, 0);
        if (stmt) sqlite3_finalize(stmt);
        return value;
    };
    const qint64 pages = pragmaInt("PRAGMA page_count");
    const qint64 free = pragmaInt("PRAGMA freelist_count");
    if (pages > 0 && free * 4 > pages) {
        sqlite3_exec(db, "VACUUM", nullptr, nullptr, nullptr);
    }
    sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
}

bool SourceBlockStore::blockById(const QByteArray &blockId, SourceBlock *block) const
{
    if (!m_db || !block) return false;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE block_id=?1");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, blockId);
    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *block = readBlock(stmt);
        found = true;
    }
    sqlite3_finalize(stmt);
    return found;
}
