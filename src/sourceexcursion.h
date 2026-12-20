#pragma once

#include <QDialog>
#include <QImage>
#include <QRectF>
#include <optional>

#include "anchor.h"
#include <QSizeF>
#include <QString>

// Full-screen source inspection: the original image/page at native
// resolution with zoom/pan and the authored crop region highlighted. The
// reader returns to the exact canvas camera they left; Escape or the back
// button closes the excursion. "Open original" hands the private source copy
// to the system application for surveys, measurements or models.
class HistoryStore;
class SourcePane;

class SourceExcursionDialog : public QDialog
{
    Q_OBJECT
public:
    SourceExcursionDialog(const QString &path, const QImage &image,
                          const QSizeF &extent, const QRectF &sourceCrop,
                          int page = 0, HistoryStore *history = nullptr,
                          QWidget *parent = nullptr);
    // Follow a verified note-anchor evidence link: select and highlight the
    // exact resolved span in the real Source surface.
    void showEvidenceAnchor(const Anchor &anchor);
    // Global/Home search result: open the source and mark the matching term
    // or semantic paragraph span.
    void showSearchHit(const QString &path, int page, const QString &query,
                       int start = -1, int end = -1, bool ocrDerived = false);

private:
    QString m_path;
    SourcePane *m_sourcePane = nullptr;
    std::optional<Anchor> m_pendingAnchor;
    QString m_pendingSearchPath;
    QString m_pendingSearchQuery;
    int m_pendingSearchPage = 0;
    int m_pendingSearchStart = -1;
    int m_pendingSearchEnd = -1;
    bool m_pendingSearchDerived = false;
    bool m_hasPendingSearch = false;
};
