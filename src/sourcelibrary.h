#pragma once

// Sources library: every source file used across the user's work, grouped by
// identity (SHA-256 of the bytes, never the path: each note, document and
// canvas keeps its own private copy of the same file). Shown in the Home
// sidebar; clicking a source filters Home to the works that use it.
//
// Building groups needs file hashes, so build() runs on a worker thread. It
// uses AnchorResolver's persistent size+mtime hash cache: after the first
// sighting of a file, a rebuild is only stat() calls.

#include <QByteArray>
#include <QDateTime>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QVector>

#include <atomic>
#include <functional>

class QListWidget;

namespace SourceLibrary {

enum class WorkKind { Note, Document, Canvas };

// One use of a source file by one work (collected on the GUI thread; O(1)).
struct Use
{
    QString path;      // the work's private copy
    QString workId;
    QString workTitle;
    WorkKind kind = WorkKind::Note;
    QString label;     // best known name: paper title, document title, or empty
};

struct Entry
{
    QByteArray sha;           // identity (raw 32 bytes)
    QString name;             // paper / document title, else the file name
    QString suffix;           // lower-case extension of a copy ("pdf", "png", …)
    QDateTime modified;       // most recent private-copy timestamp
    QStringList paths;        // every private copy with these bytes
    QVector<QString> workIds; // distinct works using it, in first-seen order
    QStringList workTitles;
};

// Cheap change key for a set of uses (no file access). Equal keys mean the
// library does not need rebuilding.
QByteArray signature(const QVector<Use> &uses);

// Group uses by file identity. Reads/stats files: call off the GUI thread.
// Returns early (partial result ignored by the caller) when `cancelled`
// becomes true. Missing files are skipped. Sorted by use count, then name.
QVector<Entry> build(const QVector<Use> &uses, const std::atomic<bool> *cancelled = nullptr);

// Fill the sidebar list (one row per entry; data roles below).
void populate(QListWidget *list, const QVector<Entry> &entries, const QByteArray &selectedSha);

enum Role { ShaRole = Qt::UserRole + 40, CountRole, KindRole };

// Paints a library row: a small kind tag, the elided name and the number of
// works on the right. No per-row widgets, no stylesheets.
class Delegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

} // namespace SourceLibrary
