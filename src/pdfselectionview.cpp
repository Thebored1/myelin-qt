#include "pdfselectionview.h"
#include "theme.h"
#include "historystore.h"
#include "pdfiumlib.h"
#include "sourceblock.h"

#include <QApplication>
#include <QFile>
#include <QClipboard>
#include <QInputDialog>
#include <QUuid>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QScreen>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "pdfselectionview_p.h"

using namespace PdfSelectionDetail;

namespace PdfSelectionDetail {
bool wordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QChar(0x00AD)
        || c == QChar(0xFFFE) || c == QLatin1Char('\'') || c == QChar(0x2019);
}

QSizeF scaledPageSize(const QPdfView *view, int page)
{
    // Mirrors QPdfView's own layout (pages sized in points * logical DPI / 72,
    // then scaled by the zoom mode).
    QSizeF size = view->document()->pagePointSize(page);
    const QScreen *screen = view->screen() ? view->screen() : QGuiApplication::primaryScreen();
    const qreal dpi = screen ? screen->logicalDotsPerInch() / 72.0 : 1.0;
    size *= dpi;
    const QMargins margins = view->documentMargins();
    const QSize viewport = view->viewport()->size();
    switch (view->zoomMode()) {
    case QPdfView::ZoomMode::FitToWidth:
        if (size.width() > 0) {
            size *= qreal(viewport.width() - margins.left() - margins.right()) / size.width();
        }
        break;
    case QPdfView::ZoomMode::FitInView: {
        const QSizeF avail(viewport.width() - margins.left() - margins.right(),
                           viewport.height() - margins.top() - margins.bottom());
        size = size.scaled(avail, Qt::KeepAspectRatio);
        break;
    }
    case QPdfView::ZoomMode::Custom:
        size *= view->zoomFactor();
        break;
    }
    return QSizeF(size.toSize());
}
} // namespace PdfSelectionDetail

PdfSelectionView::PdfSelectionView(QWidget *parent)
    : QPdfView(parent)
{
    setMouseTracking(true);
    // QPdfView fills around pages with the Dark role; match the pane surface.
    QPalette pal = palette();
    pal.setColor(QPalette::Dark, Theme::SourceBg);
    pal.setColor(QPalette::Window, Theme::SourceBg);
    setPalette(pal);
    viewport()->setPalette(pal);
    viewport()->setCursor(Qt::IBeamCursor);
    setFocusPolicy(Qt::StrongFocus);
    connect(this, &QPdfView::documentChanged, this, [this] {
        clearSelection();
        clearHighlight();
        m_marks.clear();
        m_annotations.clear();
        m_annotationsByPage.clear();
        m_undo.clear();
        m_redo.clear();
        m_selectedMark = -1;
        m_drawingMark = false;
        m_markDragging = false;
        m_holdPage = -1;
    });
}


void PdfSelectionView::setSelectionCallback(SelectionCallback callback)
{
    m_callback = std::move(callback);
}

void PdfSelectionView::setPinCallback(std::function<void()> callback)
{
    m_pin = std::move(callback);
}

void PdfSelectionView::setTransientClearedCallback(std::function<void()> callback)
{
    m_transientCleared = std::move(callback);
}

void PdfSelectionView::setParagraphCallback(ParagraphCallback callback)
{
    m_paragraph = std::move(callback);
}

void PdfSelectionView::setTool(Tool tool)
{
    if (m_tool == tool) return;
    m_tool = tool;
    m_drawingMark = false;
    m_markDragging = false;
    m_draftMark = SourceMark();
    m_regionRect = QRectF();
    m_regionPage = -1;
    updateToolCursor();
    viewport()->update();
}

void PdfSelectionView::updateToolCursor()
{
    viewport()->setCursor(m_tool == Tool::Text ? Qt::IBeamCursor
                          : m_tool == Tool::Select ? Qt::ArrowCursor
                          : m_tool == Tool::Pan ? Qt::OpenHandCursor
                                               : Qt::CrossCursor);
}

void PdfSelectionView::setMarkColor(const QColor &color)
{
    if (!color.isValid()) return;
    m_markColor = color;
    if (m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        pushAnnotationHistory();
        m_annotations[m_selectedMark].color = color;
        m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
        commitAnnotations();
    }
}

void PdfSelectionView::setMarkWidth(qreal width)
{
    m_markWidth = qBound<qreal>(0.5, width, 24.0);
    if (m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        pushAnnotationHistory();
        m_annotations[m_selectedMark].width = m_markWidth;
        m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
        commitAnnotations();
    }
}

void PdfSelectionView::setDocumentSha(const QByteArray &sha)
{
    if (m_docSha == sha) return;
    if (m_history && !m_docSha.isEmpty()) flushPendingMarksHistory();
    m_docSha = sha;
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    m_selectionCacheKey = QString::fromLatin1(sha.toHex());
    m_annotations.clear();
    m_annotationsByPage.clear();
    m_undo.clear();
    m_redo.clear();
    m_selectedMark = -1;
    viewport()->update();
}

void PdfSelectionView::setAnnotations(const QVector<SourceMark> &marks)
{
    m_annotations = marks;
    for (SourceMark &mark : m_annotations) {
        if (mark.docSha256.isEmpty()) mark.docSha256 = m_docSha;
    }
    m_undo.clear();
    m_redo.clear();
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    m_selectedMark = -1;
    rebuildAnnotationIndex();
    if (m_history && !m_docSha.isEmpty()) {
        const QString scope = QString::fromLatin1(m_docSha.toHex());
        const QByteArray live = marksSnapshotJson().toUtf8();
        if (!m_history->hasAny(QStringLiteral("marks"), scope)) {
            m_history->record(QStringLiteral("marks"), scope, live, QStringLiteral("Initial marks"));
        } else {
            const QByteArray current = m_history->currentSnapshot(QStringLiteral("marks"), scope);
            if (current.isEmpty()) {
                m_history->record(QStringLiteral("marks"), scope, live, QStringLiteral("Opened marks"));
            } else if (current != live) {
                m_history->record(QStringLiteral("marks"), scope, live,
                                  QStringLiteral("Recovered mark state"));
            }
        }
    }
    viewport()->update();
}

void PdfSelectionView::addAnnotation(const SourceMark &mark)
{
    if (!mark.isValid()) return;
    pushAnnotationHistory(QStringLiteral("Add mark"));
    m_annotations.append(mark);
    m_selectedMark = int(m_annotations.size()) - 1;
    commitAnnotations();
}

void PdfSelectionView::setAnnotationsChangedCallback(std::function<void()> callback)
{
    m_annotationsChanged = std::move(callback);
}

void PdfSelectionView::setSelectionChangedCallback(std::function<void()> callback)
{
    m_selectionChanged = std::move(callback);
}

void PdfSelectionView::setRegionSelectedCallback(
    std::function<void(int, const QRectF &)> callback)
{
    m_regionSelected = std::move(callback);
}

void PdfSelectionView::setMarkupVisible(bool visible)
{
    m_markupVisible = visible;
    viewport()->update();
}

void PdfSelectionView::zoomToRect(int page, const QRectF &rect)
{
    if (!document() || page < 0 || page >= document()->pageCount()
        || rect.width() <= 1 || rect.height() <= 1) {
        return;
    }
    const QRectF pageBounds = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (pageBounds.isEmpty() || points.isEmpty()) return;
    const qreal current = pageBounds.width() / points.width();
    const qreal desired = (viewport()->width() * 0.92) / rect.width();
    if (current > 0 && desired > 0) zoomBy(desired / current);
    if (QPdfPageNavigator *navigator = pageNavigator()) {
        navigator->jump(page, rect.topLeft());
    }
}


PdfSelectionView::~PdfSelectionView()
{
    setSourcePath(QString());
}
