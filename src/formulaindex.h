#pragma once

#include "formulaengine.h"
#include "formulaplace.h"

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QVector>

class QThread;

// Background formula recognition for the source open in Liquid.
//
// Pages are processed lazily: the pages in (and next to) the Liquid
// viewport first, then the rest of the source in reading order, one page at
// a time on a low-priority worker. Every page is stored in formula.sqlite as
// soon as it is done, so scrolling back, reopening or restarting never redoes
// work; stored pages are served without running a model. Nothing on the GUI
// thread waits for it.
class FormulaIndex : public QObject
{
    Q_OBJECT
public:
    explicit FormulaIndex(const QString &databasePath, QObject *parent = nullptr);
    ~FormulaIndex() override;

    // Cheap check (sizes only, no hashing) that the pinned models are installed.
    static bool modelsInstalled(QString *error = nullptr);

    // A page with a text layer of its own (no OCR): what Liquid shows of it as
    // text, and where its program code is, which is never read.
    struct NativePage
    {
        QVector<QPair<int, int>> prose; // page-text ranges
        QVector<QRectF> code;
        bool operator==(const NativePage &) const = default;
    };

    // The source to work on and its formula blocks (page -> boxes in page
    // units; an empty list asks for the page's other formulas only). Replaces
    // the previous source; its unfinished page is dropped.
    void setDocument(const QString &path, const QByteArray &docSha,
                     const QHash<int, QVector<QRectF>> &formulaBlocks,
                     const QHash<int, NativePage> &nativePages = {});
    void clearDocument();
    // Pages currently in view, most important first.
    void setVisiblePages(const QByteArray &docSha, const QVector<int> &pages);
    void flush(); // tests: wait until the queue is empty

signals:
    // On the GUI thread. Also emitted for pages served from the store.
    // `placement.complete` is false while the page is still being read.
    void pageReady(const QByteArray &docSha, int page, const QVector<FormulaRecord> &records,
                   const FormulaPlacement &placement);
    void progress(const QString &path, int done, int total);
    void finished(const QString &path, const QByteArray &docSha);
    void unavailable(const QString &reason);

private:
    class Worker;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
};
