#include "formulastore.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <sqlite3.h>

#include <algorithm>

namespace {

QString appDataFile(const QString &name)
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(name);
}

bool exec(sqlite3 *db, const char *sql, QString *error)
{
    char *message = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &message) == SQLITE_OK) return true;
    if (error) *error = QString::fromUtf8(message ? message : sqlite3_errmsg(db));
    sqlite3_free(message);
    return false;
}

int userVersion(sqlite3 *db)
{
    sqlite3_stmt *stmt = nullptr;
    int version = -1;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK
        && sqlite3_step(stmt) == SQLITE_ROW) {
        version = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return version;
}

bool openDb(const QString &path, sqlite3 **db, QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (sqlite3_open_v2(path.toUtf8().constData(), db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(*db));
        sqlite3_close(*db);
        *db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(*db, 2000);
    return exec(*db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;", error);
}

void bindBlob(sqlite3_stmt *stmt, int index, const QByteArray &value)
{
    sqlite3_bind_blob(stmt, index, value.constData(), int(value.size()), SQLITE_TRANSIENT);
}

void bindText(sqlite3_stmt *stmt, int index, const QString &value)
{
    const QByteArray utf8 = value.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

QString columnText(sqlite3_stmt *stmt, int column)
{
    return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, column)),
                             sqlite3_column_bytes(stmt, column));
}

QByteArray columnBlob(sqlite3_stmt *stmt, int column)
{
    return QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, column)),
                      sqlite3_column_bytes(stmt, column));
}

bool pruneExcept(sqlite3 *db, const char *const *tables, int tableCount,
                 const QSet<QByteArray> &keep, int *removed, QString *error)
{
    if (!db) return false;
    QSet<QByteArray> present;
    sqlite3_stmt *stmt = nullptr;
    const QByteArray list = QByteArray("SELECT DISTINCT doc_sha FROM ") + tables[0];
    if (sqlite3_prepare_v2(db, list.constData(), -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) present.insert(columnBlob(stmt, 0));
    }
    sqlite3_finalize(stmt);
    int count = 0;
    if (!exec(db, "BEGIN IMMEDIATE", error)) return false;
    for (const QByteArray &sha : std::as_const(present)) {
        if (keep.contains(sha)) continue;
        for (int t = 0; t < tableCount; ++t) {
            const QByteArray sql = QByteArray("DELETE FROM ") + tables[t] + " WHERE doc_sha = ?1";
            if (sqlite3_prepare_v2(db, sql.constData(), -1, &stmt, nullptr) == SQLITE_OK) {
                bindBlob(stmt, 1, sha);
                sqlite3_step(stmt);
            }
            sqlite3_finalize(stmt);
        }
        ++count;
    }
    if (!exec(db, "COMMIT", error)) {
        exec(db, "ROLLBACK", nullptr);
        return false;
    }
    if (removed) *removed = count;
    return true;
}

} // namespace

// ---------------------------------------------------------------- FormulaStore

FormulaStore::FormulaStore(const QString &path) : m_path(path) {}

FormulaStore::~FormulaStore()
{
    if (m_db) sqlite3_close(m_db);
}

QString FormulaStore::defaultPath()
{
    return appDataFile(QStringLiteral("formula.sqlite"));
}

bool FormulaStore::open(QString *error)
{
    if (m_db) return true;
    if (!openDb(m_path, &m_db, error)) return false;
    if (!migrate(error)) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

int FormulaStore::schemaVersion() const
{
    return m_db ? userVersion(m_db) : -1;
}

bool FormulaStore::migrate(QString *error)
{
    int version = userVersion(m_db);
    if (version < 0 || version > kSchemaVersion) {
        if (error) {
            *error = QStringLiteral("formula.sqlite has schema %1; this build reads up to %2")
                         .arg(version).arg(kSchemaVersion);
        }
        return false;
    }
    if (version == 0) {
        // 0 -> 1: initial schema.
        static const char *const kV1 = R"(
BEGIN;
CREATE TABLE IF NOT EXISTS pages (
    doc_sha BLOB NOT NULL,
    page INTEGER NOT NULL,
    recipe TEXT NOT NULL,
    count INTEGER NOT NULL,
    PRIMARY KEY (doc_sha, page, recipe)
);
CREATE TABLE IF NOT EXISTS formulas (
    doc_sha BLOB NOT NULL,
    page INTEGER NOT NULL,
    recipe TEXT NOT NULL,
    idx INTEGER NOT NULL,
    kind TEXT NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL,
    latex_a TEXT NOT NULL, latex_b TEXT NOT NULL,
    prob_a REAL NOT NULL, prob_b REAL NOT NULL,
    min_a REAL NOT NULL, min_b REAL NOT NULL,
    match_a REAL NOT NULL, match_b REAL NOT NULL,
    PRIMARY KEY (doc_sha, page, recipe, idx)
);
PRAGMA user_version = 1;
COMMIT;
)";
        if (!exec(m_db, kV1, error)) {
            exec(m_db, "ROLLBACK", nullptr);
            return false;
        }
        version = 1;
    }
    if (version == 1) {
        // 1 -> 2: votes of the altered views (0 = the readers agreed at once).
        static const char *const kV2 = R"(
BEGIN;
ALTER TABLE formulas ADD COLUMN votes_a INTEGER NOT NULL DEFAULT 0;
ALTER TABLE formulas ADD COLUMN votes_b INTEGER NOT NULL DEFAULT 0;
PRAGMA user_version = 2;
COMMIT;
)";
        if (!exec(m_db, kV2, error)) {
            exec(m_db, "ROLLBACK", nullptr);
            return false;
        }
        version = 2;
    }
    if (version == 2) {
        // 2 -> 3: ink nothing read, as "x y w h;..." in page units.
        static const char *const kV3 = R"(
BEGIN;
ALTER TABLE pages ADD COLUMN strays TEXT NOT NULL DEFAULT '';
PRAGMA user_version = 3;
COMMIT;
)";
        if (!exec(m_db, kV3, error)) {
            exec(m_db, "ROLLBACK", nullptr);
            return false;
        }
    }
    return true;
}

bool FormulaStore::hasPage(const QByteArray &docSha, int page, const QString &recipe) const
{
    if (!m_db) return false;
    sqlite3_stmt *stmt = nullptr;
    bool found = false;
    if (sqlite3_prepare_v2(m_db, "SELECT 1 FROM pages WHERE doc_sha=?1 AND page=?2 AND recipe=?3",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        sqlite3_bind_int(stmt, 2, page);
        bindText(stmt, 3, recipe);
        found = sqlite3_step(stmt) == SQLITE_ROW;
    }
    sqlite3_finalize(stmt);
    return found;
}

QSet<int> FormulaStore::donePages(const QByteArray &docSha, const QString &recipe) const
{
    QSet<int> pages;
    if (!m_db) return pages;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT page FROM pages WHERE doc_sha=?1 AND recipe=?2", -1,
                           &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        bindText(stmt, 2, recipe);
        while (sqlite3_step(stmt) == SQLITE_ROW) pages.insert(sqlite3_column_int(stmt, 0));
    }
    sqlite3_finalize(stmt);
    return pages;
}

QVector<FormulaRecord> FormulaStore::page(const QByteArray &docSha, int page,
                                          const QString &recipe) const
{
    QVector<FormulaRecord> out;
    if (!m_db) return out;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
                           "SELECT idx, kind, x, y, w, h, latex_a, latex_b, prob_a, prob_b, "
                           "min_a, min_b, match_a, match_b, votes_a, votes_b FROM formulas "
                           "WHERE doc_sha=?1 AND page=?2 AND recipe=?3 ORDER BY idx",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        sqlite3_bind_int(stmt, 2, page);
        bindText(stmt, 3, recipe);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            FormulaRecord r;
            r.page = page;
            r.index = sqlite3_column_int(stmt, 0);
            r.kind = columnText(stmt, 1);
            r.box = QRectF(sqlite3_column_double(stmt, 2), sqlite3_column_double(stmt, 3),
                           sqlite3_column_double(stmt, 4), sqlite3_column_double(stmt, 5));
            r.latexA = columnText(stmt, 6);
            r.latexB = columnText(stmt, 7);
            r.probA = sqlite3_column_double(stmt, 8);
            r.probB = sqlite3_column_double(stmt, 9);
            r.minA = sqlite3_column_double(stmt, 10);
            r.minB = sqlite3_column_double(stmt, 11);
            r.matchA = sqlite3_column_double(stmt, 12);
            r.matchB = sqlite3_column_double(stmt, 13);
            r.votesA = sqlite3_column_int(stmt, 14);
            r.votesB = sqlite3_column_int(stmt, 15);
            out.append(r);
        }
    }
    sqlite3_finalize(stmt);
    return out;
}

bool FormulaStore::storePage(const QByteArray &docSha, int page, const QString &recipe,
                             const QVector<FormulaRecord> &records, const QVector<QRectF> &strays,
                             QString *error)
{
    if (!m_db) return false;
    if (!exec(m_db, "BEGIN IMMEDIATE", error)) return false;
    bool ok = true;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM formulas WHERE doc_sha=?1 AND page=?2 AND recipe=?3",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        sqlite3_bind_int(stmt, 2, page);
        bindText(stmt, 3, recipe);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
    }
    sqlite3_finalize(stmt);
    if (ok && sqlite3_prepare_v2(m_db,
                                 "INSERT INTO formulas VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,"
                                 "?12,?13,?14,?15,?16,?17,?18,?19)",
                                 -1, &stmt, nullptr) == SQLITE_OK) {
        for (const FormulaRecord &r : records) {
            sqlite3_reset(stmt);
            bindBlob(stmt, 1, docSha);
            sqlite3_bind_int(stmt, 2, page);
            bindText(stmt, 3, recipe);
            sqlite3_bind_int(stmt, 4, r.index);
            bindText(stmt, 5, r.kind);
            sqlite3_bind_double(stmt, 6, r.box.x());
            sqlite3_bind_double(stmt, 7, r.box.y());
            sqlite3_bind_double(stmt, 8, r.box.width());
            sqlite3_bind_double(stmt, 9, r.box.height());
            bindText(stmt, 10, r.latexA);
            bindText(stmt, 11, r.latexB);
            sqlite3_bind_double(stmt, 12, r.probA);
            sqlite3_bind_double(stmt, 13, r.probB);
            sqlite3_bind_double(stmt, 14, r.minA);
            sqlite3_bind_double(stmt, 15, r.minB);
            sqlite3_bind_double(stmt, 16, r.matchA);
            sqlite3_bind_double(stmt, 17, r.matchB);
            sqlite3_bind_int(stmt, 18, r.votesA);
            sqlite3_bind_int(stmt, 19, r.votesB);
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                ok = false;
                break;
            }
        }
    } else {
        ok = false;
    }
    sqlite3_finalize(stmt);
    if (ok && sqlite3_prepare_v2(m_db, "INSERT OR REPLACE INTO pages VALUES (?1, ?2, ?3, ?4, ?5)", -1,
                                 &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        sqlite3_bind_int(stmt, 2, page);
        bindText(stmt, 3, recipe);
        sqlite3_bind_int(stmt, 4, int(records.size()));
        QStringList boxes;
        for (const QRectF &b : strays) {
            boxes << QStringLiteral("%1 %2 %3 %4").arg(b.x(), 0, 'f', 1).arg(b.y(), 0, 'f', 1)
                         .arg(b.width(), 0, 'f', 1).arg(b.height(), 0, 'f', 1);
        }
        bindText(stmt, 5, boxes.join(QLatin1Char(';')));
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    if (!ok) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        exec(m_db, "ROLLBACK", nullptr);
        return false;
    }
    return exec(m_db, "COMMIT", error);
}

QVector<QRectF> FormulaStore::strays(const QByteArray &docSha, int page, const QString &recipe) const
{
    QVector<QRectF> out;
    if (!m_db) return out;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT strays FROM pages WHERE doc_sha=?1 AND page=?2 AND recipe=?3",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        sqlite3_bind_int(stmt, 2, page);
        bindText(stmt, 3, recipe);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString text = columnText(stmt, 0);
            for (const QStringView box : QStringView(text).split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                const QList<QStringView> v = box.split(QLatin1Char(' '));
                if (v.size() != 4) continue;
                out.append(QRectF(v.at(0).toDouble(), v.at(1).toDouble(), v.at(2).toDouble(),
                                  v.at(3).toDouble()));
            }
        }
    }
    sqlite3_finalize(stmt);
    return out;
}

bool FormulaStore::pruneRecipes(const QByteArray &docSha, const QString &keepRecipe)
{
    if (!m_db) return false;
    bool ok = exec(m_db, "BEGIN IMMEDIATE", nullptr);
    for (const char *sql : {"DELETE FROM formulas WHERE doc_sha=?1 AND recipe<>?2",
                            "DELETE FROM pages WHERE doc_sha=?1 AND recipe<>?2"}) {
        sqlite3_stmt *stmt = nullptr;
        if (ok && sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            bindBlob(stmt, 1, docSha);
            bindText(stmt, 2, keepRecipe);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
        }
        sqlite3_finalize(stmt);
    }
    if (!ok) {
        exec(m_db, "ROLLBACK", nullptr);
        return false;
    }
    return exec(m_db, "COMMIT", nullptr);
}

bool FormulaStore::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed, QString *error)
{
    static const char *const tables[] = {"pages", "formulas"};
    return pruneExcept(m_db, tables, 2, keep, removed, error);
}

// ---------------------------------------------------------------- corrections

bool FormulaCorrection::isValid() const
{
    return page >= 0 && box.width() > 0 && box.height() > 0 && !latex.trimmed().isEmpty();
}

QJsonObject FormulaCorrection::toJson() const
{
    return QJsonObject{
        {QStringLiteral("page"), page},
        {QStringLiteral("box"), QJsonArray{box.x(), box.y(), box.width(), box.height()}},
        {QStringLiteral("latex"), latex},
        {QStringLiteral("confirmed"), confirmed},
        {QStringLiteral("modified"), modifiedMs},
    };
}

FormulaCorrection FormulaCorrection::fromJson(const QJsonObject &json)
{
    FormulaCorrection c;
    c.page = json.value(QStringLiteral("page")).toInt(-1);
    const QJsonArray box = json.value(QStringLiteral("box")).toArray();
    if (box.size() == 4) {
        c.box = QRectF(box.at(0).toDouble(), box.at(1).toDouble(), box.at(2).toDouble(),
                       box.at(3).toDouble());
    }
    c.latex = json.value(QStringLiteral("latex")).toString();
    c.confirmed = json.value(QStringLiteral("confirmed")).toBool();
    c.modifiedMs = qint64(json.value(QStringLiteral("modified")).toDouble());
    return c;
}

FormulaCorrectionStore::FormulaCorrectionStore(const QString &path) : m_path(path) {}

FormulaCorrectionStore::~FormulaCorrectionStore()
{
    if (m_db) sqlite3_close(m_db);
}

QString FormulaCorrectionStore::defaultPath()
{
    return appDataFile(QStringLiteral("formulacorrections.sqlite"));
}

bool FormulaCorrectionStore::open(QString *error)
{
    if (m_db) return true;
    if (!openDb(m_path, &m_db, error)) return false;
    if (!migrate(error)) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

int FormulaCorrectionStore::schemaVersion() const
{
    return m_db ? userVersion(m_db) : -1;
}

bool FormulaCorrectionStore::migrate(QString *error)
{
    const int version = userVersion(m_db);
    if (version < 0 || version > kSchemaVersion) {
        if (error) {
            *error = QStringLiteral("formulacorrections.sqlite has schema %1; this build reads up to %2")
                         .arg(version).arg(kSchemaVersion);
        }
        return false;
    }
    if (version == 0) {
        static const char *const kV1 = R"(
BEGIN;
CREATE TABLE IF NOT EXISTS corrections (
    doc_sha BLOB NOT NULL,
    page INTEGER NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL,
    latex TEXT NOT NULL,
    confirmed INTEGER NOT NULL,
    modified INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS corrections_doc ON corrections(doc_sha, page);
PRAGMA user_version = 1;
COMMIT;
)";
        if (!exec(m_db, kV1, error)) {
            exec(m_db, "ROLLBACK", nullptr);
            return false;
        }
    }
    return true;
}

QVector<FormulaCorrection> FormulaCorrectionStore::corrections(const QByteArray &docSha) const
{
    QVector<FormulaCorrection> out;
    if (!m_db) return out;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
                           "SELECT page, x, y, w, h, latex, confirmed, modified FROM corrections "
                           "WHERE doc_sha=?1 ORDER BY page, y, x",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            FormulaCorrection c;
            c.page = sqlite3_column_int(stmt, 0);
            c.box = QRectF(sqlite3_column_double(stmt, 1), sqlite3_column_double(stmt, 2),
                           sqlite3_column_double(stmt, 3), sqlite3_column_double(stmt, 4));
            c.latex = columnText(stmt, 5);
            c.confirmed = sqlite3_column_int(stmt, 6) != 0;
            c.modifiedMs = sqlite3_column_int64(stmt, 7);
            out.append(c);
        }
    }
    sqlite3_finalize(stmt);
    return out;
}

bool FormulaCorrectionStore::replaceAll(const QByteArray &docSha,
                                        const QVector<FormulaCorrection> &corrections,
                                        QString *error)
{
    if (!m_db) return false;
    if (!exec(m_db, "BEGIN IMMEDIATE", error)) return false;
    bool ok = true;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM corrections WHERE doc_sha=?1", -1, &stmt, nullptr)
        == SQLITE_OK) {
        bindBlob(stmt, 1, docSha);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
    }
    sqlite3_finalize(stmt);
    if (ok && sqlite3_prepare_v2(m_db, "INSERT INTO corrections VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9)",
                                 -1, &stmt, nullptr) == SQLITE_OK) {
        for (const FormulaCorrection &c : corrections) {
            if (!c.isValid()) continue;
            sqlite3_reset(stmt);
            bindBlob(stmt, 1, docSha);
            sqlite3_bind_int(stmt, 2, c.page);
            sqlite3_bind_double(stmt, 3, c.box.x());
            sqlite3_bind_double(stmt, 4, c.box.y());
            sqlite3_bind_double(stmt, 5, c.box.width());
            sqlite3_bind_double(stmt, 6, c.box.height());
            bindText(stmt, 7, c.latex);
            sqlite3_bind_int(stmt, 8, c.confirmed ? 1 : 0);
            sqlite3_bind_int64(stmt, 9, c.modifiedMs);
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                ok = false;
                break;
            }
        }
    } else {
        ok = false;
    }
    sqlite3_finalize(stmt);
    if (!ok) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        exec(m_db, "ROLLBACK", nullptr);
        return false;
    }
    return exec(m_db, "COMMIT", error);
}

bool FormulaCorrectionStore::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed,
                                                  QString *error)
{
    static const char *const tables[] = {"corrections"};
    return pruneExcept(m_db, tables, 1, keep, removed, error);
}

QByteArray FormulaCorrectionStore::snapshot(const QVector<FormulaCorrection> &corrections)
{
    QVector<FormulaCorrection> sorted;
    for (const FormulaCorrection &c : corrections) {
        if (c.isValid()) sorted.append(c);
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const FormulaCorrection &a, const FormulaCorrection &b) {
        if (a.page != b.page) return a.page < b.page;
        if (a.box.y() != b.box.y()) return a.box.y() < b.box.y();
        return a.box.x() < b.box.x();
    });
    QJsonArray array;
    for (const FormulaCorrection &c : sorted) array.append(c.toJson());
    const QJsonObject root{{QStringLiteral("schema_version"), kSnapshotSchemaVersion},
                           {QStringLiteral("corrections"), array}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool FormulaCorrectionStore::fromSnapshot(const QByteArray &bytes, QVector<FormulaCorrection> *out,
                                          QString *error)
{
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("formula corrections snapshot is not a JSON object");
        return false;
    }
    const QJsonObject root = doc.object();
    const int version = root.value(QStringLiteral("schema_version")).toInt(-1);
    if (version < 1 || version > kSnapshotSchemaVersion) {
        if (error) {
            *error = QStringLiteral("formula corrections schema %1 is not supported (reads up to %2)")
                         .arg(version).arg(kSnapshotSchemaVersion);
        }
        return false;
    }
    out->clear();
    for (const QJsonValue &v : root.value(QStringLiteral("corrections")).toArray()) {
        const FormulaCorrection c = FormulaCorrection::fromJson(v.toObject());
        if (!c.isValid()) {
            if (error) *error = QStringLiteral("invalid formula correction in snapshot");
            return false;
        }
        out->append(c);
    }
    return true;
}

int FormulaCorrectionStore::match(const QVector<FormulaCorrection> &corrections, int page,
                                  const QRectF &box)
{
    int best = -1;
    qreal bestIou = 0.5;
    const qreal area = box.width() * box.height();
    for (int i = 0; i < corrections.size(); ++i) {
        const FormulaCorrection &c = corrections.at(i);
        if (c.page != page) continue;
        const QRectF inter = c.box.intersected(box);
        const qreal ia = inter.width() * inter.height();
        const qreal uni = area + c.box.width() * c.box.height() - ia;
        const qreal iou = uni > 0 ? ia / uni : 0;
        if (iou >= bestIou) {
            bestIou = iou;
            best = i;
        }
    }
    return best;
}

// ---------------------------------------------------------------- status

namespace FormulaStatus {

// Measured on Coxeter (506 displayed formulas, docs/liquid-sources.md): when
// both readers agree, 471 of 472 readings are right; render-and-compare
// does not separate right from wrong readings in old typefaces, so it never
// makes a reading trusted. A reading that does not render, or that has a sign
// both are known to misread (FormulaLatex::misread), is never trusted.
Status of(const FormulaRecord &record, const FormulaCorrection *correction)
{
    if (correction) return Corrected;
    if (record.partial) return Pending;
    if (!record.agreed()) return NeedsReview;
    if (FormulaLatex::misread(record.best())) return NeedsReview;
    return record.bestMatch() >= 0 ? Trusted : NeedsReview;
}

QString text(const FormulaRecord &record, const FormulaCorrection *correction)
{
    if (correction) return correction->latex;
    return FormulaLatex::tidy(record.best());
}

} // namespace FormulaStatus
