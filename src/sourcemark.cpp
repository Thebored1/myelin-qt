#include "sourcemark.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QUuid>
#include <sqlite3.h>

#include <algorithm>
#include <cmath>

QRectF SourceMark::bounds() const
{
    if (!rect.isNull() && rect.width() > 0 && rect.height() > 0) return rect;
    if (points.isEmpty()) return {};
    QRectF r(points.first(), points.first());
    for (const QPointF &p : points) {
        r.setLeft(qMin(r.left(), p.x()));
        r.setTop(qMin(r.top(), p.y()));
        r.setRight(qMax(r.right(), p.x()));
        r.setBottom(qMax(r.bottom(), p.y()));
    }
    return r.adjusted(-width, -width, width, width);
}

bool SourceMark::isValid() const
{
    if (page < 0 || id.isEmpty()) return false;
    switch (kind) {
    case SourceMarkKind::Highlight:
        return end > start && !text.isEmpty();
    case SourceMarkKind::Ink:
        return points.size() >= 2;
    case SourceMarkKind::Label:
        return !text.isEmpty() && !rect.isNull();
    case SourceMarkKind::Line:
    case SourceMarkKind::Arrow:
        return points.size() >= 2;
    case SourceMarkKind::Region:
        return !rect.isNull() && rect.width() > 0 && rect.height() > 0;
    default:
        return !rect.isNull() && rect.width() > 0 && rect.height() > 0;
    }
}

QJsonObject SourceMark::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("id"), id);
    o.insert(QStringLiteral("page"), page);
    o.insert(QStringLiteral("kind"), int(kind));
    o.insert(QStringLiteral("color"), color.name(QColor::HexArgb));
    o.insert(QStringLiteral("width"), width);
    o.insert(QStringLiteral("text"), text);
    o.insert(QStringLiteral("start"), start);
    o.insert(QStringLiteral("end"), end);
    if (!blockId.isEmpty()) {
        o.insert(QStringLiteral("block_id"), QString::fromLatin1(blockId.toHex()));
        o.insert(QStringLiteral("block_start"), blockStart);
        o.insert(QStringLiteral("block_end"), blockEnd);
    }
    if (!rect.isNull()) {
        o.insert(QStringLiteral("rect"), QJsonArray{rect.x(), rect.y(), rect.width(), rect.height()});
    }
    if (!points.isEmpty()) {
        QJsonArray list;
        for (const QPointF &p : points) list.append(QJsonArray{p.x(), p.y()});
        o.insert(QStringLiteral("points"), list);
    }
    o.insert(QStringLiteral("created"), created.toString(Qt::ISODateWithMs));
    o.insert(QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs));
    return o;
}

SourceMark SourceMark::fromJson(const QJsonObject &json)
{
    SourceMark mark;
    mark.id = json.value(QStringLiteral("id")).toString();
    mark.page = json.value(QStringLiteral("page")).toInt();
    mark.kind = SourceMarkKind(qBound(0, json.value(QStringLiteral("kind")).toInt(), 7));
    mark.color = QColor(json.value(QStringLiteral("color")).toString());
    if (!mark.color.isValid()) mark.color = QColor(255, 214, 64);
    mark.width = json.value(QStringLiteral("width")).toDouble(2.0);
    mark.text = json.value(QStringLiteral("text")).toString();
    mark.start = json.value(QStringLiteral("start")).toInt();
    mark.end = json.value(QStringLiteral("end")).toInt();
    mark.blockId = QByteArray::fromHex(
        json.value(QStringLiteral("block_id")).toString().toLatin1());
    mark.blockStart = json.value(QStringLiteral("block_start")).toInt();
    mark.blockEnd = json.value(QStringLiteral("block_end")).toInt();
    const QJsonArray rect = json.value(QStringLiteral("rect")).toArray();
    if (rect.size() == 4) {
        mark.rect = QRectF(rect.at(0).toDouble(), rect.at(1).toDouble(),
                           rect.at(2).toDouble(), rect.at(3).toDouble());
    }
    const QJsonArray points = json.value(QStringLiteral("points")).toArray();
    for (const QJsonValue &value : points) {
        const QJsonArray p = value.toArray();
        if (p.size() == 2) mark.points.append(QPointF(p.at(0).toDouble(), p.at(1).toDouble()));
    }
    mark.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(),
                                         Qt::ISODateWithMs);
    mark.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(),
                                          Qt::ISODateWithMs);
    if (!mark.created.isValid()) mark.created = QDateTime::currentDateTime();
    if (!mark.modified.isValid()) mark.modified = mark.created;
    return mark;
}

void paintSourceMarks(QPainter &painter, const QVector<SourceMark> &marks, int page,
                      const QRectF &target, const QSizeF &pageSize)
{
    if (pageSize.isEmpty() || target.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(target.topLeft());
    painter.scale(target.width() / pageSize.width(), target.height() / pageSize.height());
    for (const SourceMark &mark : marks) {
        if (mark.page != page) continue;
        if (mark.kind == SourceMarkKind::Highlight) {
            QColor color = mark.color;
            color.setAlpha(100);
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRect(mark.rect);
            continue;
        }
        QPen pen(mark.color, mark.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        switch (mark.kind) {
        case SourceMarkKind::Ink: {
            if (mark.points.size() >= 2) {
                QPainterPath path(mark.points.first());
                for (int i = 1; i < mark.points.size(); ++i) path.lineTo(mark.points.at(i));
                painter.drawPath(path);
            }
            break;
        }
        case SourceMarkKind::Label: {
            QColor fill = mark.color;
            fill.setAlpha(220);
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawRoundedRect(mark.rect, 3, 3);
            QFont font = painter.font();
            font.setPixelSize(11);
            painter.setFont(font);
            painter.setPen(Qt::white);
            painter.drawText(mark.rect.adjusted(4, 2, -4, -2),
                             Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignVCenter, mark.text);
            break;
        }
        case SourceMarkKind::Box:
        case SourceMarkKind::Region:
            painter.drawRect(mark.rect);
            break;
        case SourceMarkKind::Ellipse:
            painter.drawEllipse(mark.rect);
            break;
        case SourceMarkKind::Line:
        case SourceMarkKind::Arrow:
            if (mark.points.size() >= 2) {
                const QPointF from = mark.points.first();
                const QPointF to = mark.points.last();
                painter.drawLine(from, to);
                if (mark.kind == SourceMarkKind::Arrow) {
                    const QLineF line(from, to);
                    const qreal angle = std::atan2(-line.dy(), line.dx());
                    const qreal size = qMax<qreal>(8, mark.width * 3.5);
                    painter.drawLine(to, to - QPointF(std::cos(angle - M_PI / 7) * size,
                                                       -std::sin(angle - M_PI / 7) * size));
                    painter.drawLine(to, to - QPointF(std::cos(angle + M_PI / 7) * size,
                                                       -std::sin(angle + M_PI / 7) * size));
                }
            }
            break;
        default:
            break;
        }
    }
    painter.restore();
}

namespace {
bool exec(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}
} // namespace

SourceMarkStore::SourceMarkStore(const QString &databasePath)
    : m_path(databasePath)
{
}

SourceMarkStore::~SourceMarkStore()
{
    if (m_db) sqlite3_close(m_db);
}

bool SourceMarkStore::open(QString *error)
{
    if (m_db) return true;
    if (sqlite3_open_v2(m_path.toUtf8().constData(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        return false;
    }
    sqlite3_busy_timeout(m_db, 2000);
    if (!exec(m_db, "PRAGMA journal_mode=WAL")
        || !exec(m_db, "CREATE TABLE IF NOT EXISTS marks("
                       "id TEXT PRIMARY KEY, doc_sha BLOB NOT NULL, page INTEGER NOT NULL,"
                       "kind INTEGER NOT NULL, payload TEXT NOT NULL)")
        || !exec(m_db, "CREATE INDEX IF NOT EXISTS marks_doc ON marks(doc_sha, page)")) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    return true;
}

bool SourceMarkStore::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed,
                                           QString *error)
{
    if (!m_db && !open(error)) return false;
    const auto fail = [&] {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    };
    if (!exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_mark_docs(sha BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE; DELETE FROM keep_mark_docs;")) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    sqlite3_stmt *insert = nullptr;
    if (sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_mark_docs(sha) VALUES (?1)",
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
    if (!exec(m_db, "DELETE FROM marks WHERE doc_sha NOT IN (SELECT sha FROM keep_mark_docs)")) {
        return fail();
    }
    const int deleted = sqlite3_changes(m_db);
    if (!exec(m_db, "COMMIT; DELETE FROM keep_mark_docs;")) return fail();
    if (removed) *removed = deleted;
    return true;
}

QVector<SourceMark> SourceMarkStore::load(const QByteArray &docSha) const
{
    QVector<SourceMark> marks;
    if (!m_db) return marks;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "SELECT payload FROM marks WHERE doc_sha=?1 ORDER BY page, id",
            -1, &stmt, nullptr) != SQLITE_OK) {
        return marks;
    }
    sqlite3_bind_blob(stmt, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QByteArray payload(
            static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
            sqlite3_column_bytes(stmt, 0));
        const QJsonObject json = QJsonDocument::fromJson(payload).object();
        SourceMark mark = SourceMark::fromJson(json);
        if (mark.isValid()) {
            mark.docSha256 = docSha;
            marks.append(mark);
        }
    }
    sqlite3_finalize(stmt);
    return marks;
}

bool SourceMarkStore::replaceAll(const QByteArray &docSha, const QVector<SourceMark> &marks,
                                 QString *error)
{
    if (!m_db && !open(error)) return false;
    if (!exec(m_db, "BEGIN IMMEDIATE")) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    sqlite3_stmt *del = nullptr;
    sqlite3_stmt *ins = nullptr;
    bool ok = sqlite3_prepare_v2(m_db, "DELETE FROM marks WHERE doc_sha=?1", -1, &del, nullptr)
        == SQLITE_OK;
    if (ok) {
        sqlite3_bind_blob(del, 1, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
        ok = sqlite3_step(del) == SQLITE_DONE;
        sqlite3_finalize(del);
    }
    if (ok) {
        ok = sqlite3_prepare_v2(m_db,
            "INSERT INTO marks(id, doc_sha, page, kind, payload) VALUES (?1,?2,?3,?4,?5)",
            -1, &ins, nullptr) == SQLITE_OK;
    }
    if (ok) {
        for (const SourceMark &mark : marks) {
            if (!mark.isValid()) continue;
            const QByteArray payload = QJsonDocument(mark.toJson()).toJson(QJsonDocument::Compact);
            sqlite3_bind_text(ins, 1, mark.id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_blob(ins, 2, docSha.constData(), int(docSha.size()), SQLITE_TRANSIENT);
            sqlite3_bind_int(ins, 3, mark.page);
            sqlite3_bind_int(ins, 4, int(mark.kind));
            sqlite3_bind_text(ins, 5, payload.constData(), int(payload.size()), SQLITE_TRANSIENT);
            if (sqlite3_step(ins) != SQLITE_DONE) {
                ok = false;
                break;
            }
            sqlite3_reset(ins);
            sqlite3_clear_bindings(ins);
        }
        sqlite3_finalize(ins);
    }
    if (!ok) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    if (!exec(m_db, "COMMIT")) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}