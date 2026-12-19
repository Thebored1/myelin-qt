#include "sourcepane.h"
#include "sourcedock.h"

#include <QApplication>
#include <QClipboard>
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageNavigator>
#include <QPdfPageRenderer>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>

#include "anchor.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "ocr.h"
#include "theme.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QPlainTextEdit>

#include <atomic>
#include <cstdio>
#include <memory>
#include <QThread>
#include <QTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeView>
#include <QUuid>

#include <limits>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

#include "sourcepane_p.h"

using namespace SourcePaneDetail;

namespace SourcePaneDetail {

QString sourceViewGroupFor(const QString &path)
{
    const QByteArray key = QCryptographicHash::hash(
        QFileInfo(path).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1);
    return QStringLiteral("sourceview/path/") + QString::fromLatin1(key.toHex());
}

bool storedLiquidFor(const QString &path)
{
    if (path.isEmpty()) return false;
    return QSettings().value(sourceViewGroupFor(path) + QStringLiteral("/liquid"), false).toBool();
}

void storeLiquidFor(const QString &path, bool enabled)
{
    if (path.isEmpty()) return;
    QSettings().setValue(sourceViewGroupFor(path) + QStringLiteral("/liquid"), enabled);
}

// Lay out one toolbar group: items fill the first line and the remainder
// moves to hidden wrapped lines behind the "⋯" toggle. This is the same
// algorithm as the note format bar (layoutFormatBar in mainwindow.cpp), so
// both toolbars collapse at the same widths.
void layoutToolGroup(QWidget *host, QWidget *rowWidget, QWidget *overflowWidget,
                     QPushButton *more, const QVector<QWidget *> &items,
                     int &cachedWidth, int available)
{
    if (!rowWidget || !overflowWidget || !more || available <= 0) return;
    if (available == cachedWidth) return;
    cachedWidth = available;

    auto *row = static_cast<QHBoxLayout *>(rowWidget->layout());
    auto *overflow = static_cast<QVBoxLayout *>(overflowWidget->layout());
    while (QLayoutItem *item = row->takeAt(0)) delete item;
    // Move items out of old overflow lines before deleting those lines.
    for (QWidget *w : items) w->setParent(host);
    more->setParent(host);
    while (QLayoutItem *item = overflow->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    const int spacing = row->spacing();
    auto width = [spacing](QWidget *w) { return w->sizeHint().width() + spacing; };
    int total = 0;
    for (QWidget *w : items) total += width(w);
    const bool overflowing = total > available;
    const int budget = overflowing ? available - width(more) : available;

    // First line limited by budget, the rest by the full width.
    QVector<QVector<QWidget *>> lines(1);
    int used = 0;
    for (QWidget *w : items) {
        const int limit = lines.size() == 1 ? budget : available;
        if (used + width(w) > limit && !lines.last().isEmpty()) {
            lines.append(QVector<QWidget *>());
            used = 0;
        }
        lines.last().append(w);
        used += width(w);
    }
    for (int l = 0; l < lines.size(); ++l) {
        QHBoxLayout *line = row;
        if (l > 0) {
            auto *holder = new QWidget(overflowWidget);
            line = new QHBoxLayout(holder);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(spacing);
            overflow->addWidget(holder);
        }
        for (int i = 0; i < lines[l].size(); ++i) {
            QWidget *w = lines[l][i];
            line->addWidget(w);
            // Separators only between groups, never at a line's edge.
            const bool separator = w->property("_separator").toBool();
            w->setVisible(!(separator && (i == 0 || i == lines[l].size() - 1)));
        }
        line->addStretch(1);
    }
    if (overflowing) row->addWidget(more);
    more->setVisible(overflowing);
    overflowWidget->setVisible(overflowing && more->isChecked());
}

bool renderMarkedPdf(QPdfDocument &document, const QVector<SourceMark> &marks,
                     const QString &path, QString *error)
{
    {
        QPdfWriter writer(path);
        writer.setResolution(72);
        writer.setPageMargins(QMarginsF(0, 0, 0, 0));
        QPainter painter(&writer);
        if (!painter.isActive()) {
            if (error) *error = QStringLiteral("The PDF could not be written.");
            return false;
        }
        for (int page = 0; page < document.pageCount(); ++page) {
            const QSizeF size = document.pagePointSize(page);
            if (size.isEmpty()) continue;
            writer.setPageSize(QPageSize(size, QPageSize::Point));
            if (page > 0) writer.newPage();
            QPdfDocumentRenderOptions options;
            options.setScaledSize((size * 2.0).toSize());
            const QImage image = document.render(page, (size * 2.0).toSize(), options);
            if (!image.isNull()) {
                painter.drawImage(QRectF(QPointF(0, 0), size), image);
            }
            paintSourceMarks(painter, marks, page, QRectF(QPointF(0, 0), size), size);
        }
        painter.end();
    }
    if (QFileInfo(path).size() <= 0) {
        if (error) *error = QStringLiteral("The PDF could not be written.");
        return false;
    }
    return true;
}
} // namespace SourcePaneDetail
