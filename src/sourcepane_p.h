#pragma once

#include "sourcemark.h"

#include <QString>
#include <QVector>

class QPdfDocument;
class QPushButton;
class QWidget;

// Small shared helpers for the SourcePane implementation units. All names
// are implementation details of the pane, not public API.
namespace SourcePaneDetail {
QString sourceViewGroupFor(const QString &path);
bool storedLiquidFor(const QString &path);
void storeLiquidFor(const QString &path, bool enabled);
void layoutToolGroup(QWidget *host, QWidget *rowWidget, QWidget *overflowWidget,
                     QPushButton *more, const QVector<QWidget *> &items,
                     int &cachedWidth, int available);
bool renderMarkedPdf(QPdfDocument &document, const QVector<SourceMark> &marks,
                     const QString &path, QString *error);
} // namespace SourcePaneDetail
