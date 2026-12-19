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

private:
    QString m_path;
    SourcePane *m_sourcePane = nullptr;
    std::optional<Anchor> m_pendingAnchor;
};
