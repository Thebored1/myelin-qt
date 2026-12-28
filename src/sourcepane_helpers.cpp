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
