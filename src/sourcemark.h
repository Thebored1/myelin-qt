#pragma once

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QJsonObject>
#include <QSet>
#include <QPointF>
#include <QRectF>

class QPainter;
#include <QString>
#include <QVector>

enum class SourceMarkKind : int
{
    Highlight = 0,
    Ink,
    Label,
    Box,
    Ellipse,
    Line,
    Arrow,
    Region,
};

// A mark on one page of one immutable source. Coordinates are page points
// (top-left origin); text highlights also carry the page-local span and the
// optional block identity, the same substrate note anchors use.
struct SourceMark
{
    QString id;
    QByteArray docSha256;
    int page = 0;
    SourceMarkKind kind = SourceMarkKind::Highlight;
    QColor color {255, 214, 64};
    qreal width = 2.0;
    QRectF rect;
    QVector<QPointF> points;
    QString text; // label text, or the exact highlighted characters
    int start = 0;
    int end = 0;
    QByteArray blockId;
    int blockStart = 0;
    int blockEnd = 0;
    QDateTime created;
    QDateTime modified;

    QRectF bounds() const;
    bool isValid() const;
    QJsonObject toJson() const;
    static SourceMark fromJson(const QJsonObject &json);
};

// Paint the marks of one page into a page-sized target (used by flattened
// PDF export). The target may be scaled; pageSize is in page points.
void paintSourceMarks(QPainter &painter, const QVector<SourceMark> &marks, int page,
                      const QRectF &target, const QSizeF &pageSize);

// Source marks live in their own SQLite database, keyed by doc_sha + page.
// The document bytes are the identity: identical copies share annotations,
// and the PDF itself is never touched. replaceAll is transactional; marks are
// small enough that a per-action replace is simpler and safer than diffs.
class SourceMarkStore
{
public:
    explicit SourceMarkStore(const QString &databasePath);
    ~SourceMarkStore();

    bool open(QString *error = nullptr);
    QVector<SourceMark> load(const QByteArray &docSha) const;
    bool replaceAll(const QByteArray &docSha, const QVector<SourceMark> &marks,
                    QString *error = nullptr);
    // Drop marks for documents no longer present in `keep` (background GC).
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr,
                              QString *error = nullptr);

private:
    QString m_path;
    struct sqlite3 *m_db = nullptr;
};