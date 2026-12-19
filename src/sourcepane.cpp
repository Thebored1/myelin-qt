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
#include "imageview.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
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


SourcePane::SourcePane(QWidget *parent)
    : QWidget(parent)
    , m_pdfView(new PdfSelectionView(this))
    , mTextView(new QTextBrowser(this))
    , m_plainView(new QPlainTextEdit(this))
    , m_liquidView(new LiquidView(this))
    , m_stack(new QStackedWidget(this))
    , m_imageView(new ImageSourceView(this))
    , m_dock(new SourceDock(this))
    , m_addButton(new QPushButton(QStringLiteral("+ Source"), this))
    , m_removeButton(new QPushButton(QStringLiteral("Remove"), this))
    , m_pinButton(new QPushButton(QStringLiteral("Pin quote"), this))
    , m_statusLabel(new QLabel(this))
{
    buildUi();
}

SourcePane::~SourcePane()
{
    // Persist the page/zoom before the widgets go away, and stop the debounce
    // timer so it can never fire against a destroyed view.
    if (m_viewSaveTimer) m_viewSaveTimer->stop();
    saveSourceView();
    if (m_findThread) {
        m_findLatest->store(0);
        m_findThread->quit();
        m_findThread->wait();
    }
    m_pdfView->flushHistory();
    delete m_markStore;
    m_markStore = nullptr;
}
