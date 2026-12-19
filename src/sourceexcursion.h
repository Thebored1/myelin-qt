#pragma once

#include <QDialog>
#include <QImage>
#include <QRectF>
#include <QSizeF>
#include <QString>

// Full-screen source inspection: the original image/page at native
// resolution with zoom/pan and the authored crop region highlighted. The
// reader returns to the exact canvas camera they left; Escape or the back
// button closes the excursion. "Open original" hands the private source copy
// to the system application for surveys, measurements or models.
class HistoryStore;

class SourceExcursionDialog : public QDialog
{
    Q_OBJECT
public:
    SourceExcursionDialog(const QString &path, const QImage &image,
                          const QSizeF &extent, const QRectF &sourceCrop,
                          int page = 0, HistoryStore *history = nullptr,
                          QWidget *parent = nullptr);

private:
    QString m_path;
};
