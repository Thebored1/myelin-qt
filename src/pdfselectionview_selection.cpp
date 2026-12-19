#include "pdfselectionview.h"
#include "theme.h"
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

void PdfSelectionView::clearSelection()
{
    m_selectionPage = -1;
    m_selection.reset();
    m_selectionPreview = false;
    m_previewBounds.clear();
    m_previewPage = -1;
    viewport()->update();
}

void PdfSelectionView::setHighlight(int page, int start, int length, const QColor &color,
                                    bool transient)
{
    m_ocrHighlightPage = -1;
    m_ocrHighlightBoxes.clear();
    m_ocrHighlightTransient = false;
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        clearHighlight();
        return;
    }
    // Through the span cache: highlighting and then selecting the same span
    // (search hits, Ctrl+F) parses the page once, not twice.
    const auto selection = selectionAt(page, start, length);
    if (!selection) {
        clearHighlight();
        return;
    }
    m_highlightPage = page;
    m_highlight = *selection;
    m_highlightColor = color;
    m_highlightTransient = transient;
    viewport()->update();
}

std::optional<QPdfSelection> PdfSelectionView::selectionAt(int page, int start, int length)
{
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        return std::nullopt;
    }
    const QString key = QStringLiteral("%1:%2:%3").arg(page).arg(start).arg(length);
    auto &spans = m_selectionCache[m_selectionCacheKey];
    auto it = spans.constFind(key);
    if (it != spans.constEnd()) {
        return it.value();
    }
    const QPdfSelection selection = document()->getSelectionAtIndex(page, start, length);
    spans.insert(key, selection);
    return selection;
}

void PdfSelectionView::setMarks(const QVector<Mark> &marks, const QString &documentKey)
{
    m_selectionCacheKey = documentKey;
    if (!m_selectionCache.contains(documentKey)) {
        // Keep geometry for the handful of documents a session cycles
        // through; opening an unrelated note must not evict the others.
        if (m_selectionCache.size() >= 16) {
            m_selectionCache.clear();
        }
        m_selectionCache.insert(documentKey, {});
    }
    m_marks.clear();
    if (document()) {
        // Only offsets here. Geometry is fetched in paintEvent for the marks
        // on visible pages, so pinning a whole-document quote stays instant.
        for (const Mark &mark : marks) {
            if (mark.page >= 0 && mark.page < document()->pageCount() && mark.length > 0) {
                m_marks.append({mark.page, mark.start, mark.length, mark.color,
                                std::nullopt, false});
            }
        }
    }
    viewport()->update();
}

void PdfSelectionView::setOcrHighlight(int page, const QVector<QRectF> &boxes,
                                      const QColor &color, bool transient)
{
    m_highlightPage = -1;
    m_highlight.reset();
    m_highlightTransient = false;
    m_ocrHighlightPage = -1;
    m_ocrHighlightBoxes.clear();
    m_ocrHighlightTransient = false;
    if (!document() || page < 0 || page >= document()->pageCount() || boxes.isEmpty()) {
        viewport()->update();
        return;
    }
    m_ocrHighlightPage = page;
    m_ocrHighlightBoxes = boxes;
    m_ocrHighlightColor = color;
    m_ocrHighlightTransient = transient;
    viewport()->update();
}

void PdfSelectionView::clearHighlight()
{
    m_highlightPage = -1;
    m_highlight.reset();
    m_highlightTransient = false;
    m_ocrHighlightPage = -1;
    m_ocrHighlightBoxes.clear();
    m_ocrHighlightTransient = false;
    viewport()->update();
}

void PdfSelectionView::selectSpan(int page, int start, int length)
{
    const auto selection = selectionAt(page, start, length);
    if (!selection) {
        return;
    }
    m_selectionPage = page;
    m_selection = *selection;
    m_selectionPreview = false;
    m_previewBounds.clear();
    m_previewPage = -1;
    m_dragging = false;
    viewport()->update();
    notify();
}


QList<QPolygonF> PdfSelectionView::previewBoundsForRange(int page, int start, int end) const
{
    QList<QPolygonF> polygons;
    if (!document() || page < 0 || page >= document()->pageCount()) return polygons;
    const PageChars *chars = pageChars(page);
    if (!chars || chars->text.isEmpty()) return polygons;
    const int size = int(chars->text.size());
    start = qBound(0, start, size);
    end = qBound(start, end, size);
    if (end <= start) return polygons;
    for (int i = 0; i < chars->boxes.size(); ++i) {
        const int index = i < chars->index.size() ? chars->index.at(i) : -1;
        if (index < start || index >= end) continue;
        const QRectF &box = chars->boxes.at(i);
        QPolygonF polygon;
        polygon << box.topLeft() << box.topRight() << box.bottomRight() << box.bottomLeft();
        polygons.append(polygon);
    }
    return polygons;
}

void PdfSelectionView::updateSelection(QPointF to)
{
    if (m_selectionPage < 0) {
        return;
    }
    const QPointF start = toPagePoint(m_press, m_selectionPage);
    const QPointF end = toPagePoint(to, m_selectionPage);
    m_selection = document()->getSelection(m_selectionPage, start, end);
    m_selectionPreview = false;
    m_previewBounds.clear();
    m_previewPage = -1;
    viewport()->update();
}

void PdfSelectionView::updateSelectionPreview(QPointF to)
{
    if (m_selectionPage < 0) return;
    const QPointF startPoint = toPagePoint(m_press, m_selectionPage);
    const QPointF endPoint = toPagePoint(to, m_selectionPage);
    const int a = charAt(m_selectionPage, startPoint);
    const int b = charAt(m_selectionPage, endPoint);
    if (a < 0 || b < 0) {
        updateSelection(to); // pdfium geometry unavailable: exact fallback
        return;
    }
    const int lo = qMin(a, b);
    const int hi = qMax(a, b) + 1;
    const QList<QPolygonF> bounds = previewBoundsForRange(m_selectionPage, lo, hi);
    if (bounds.isEmpty()) {
        updateSelection(to);
        return;
    }
    m_previewPage = m_selectionPage;
    m_previewBounds = bounds;
    m_selectionPreview = true;
    viewport()->update();
}

void PdfSelectionView::selectSpanAtIndex(int page, int start, int end)
{
    if (!document() || page < 0 || page >= document()->pageCount()) {
        return;
    }
    const int size = int(document()->getAllText(page).text().size());
    start = qBound(0, start, size);
    end = qBound(start, end, size);
    if (end <= start) {
        return;
    }
    m_selectionPage = page;
    m_selection = document()->getSelectionAtIndex(page, start, end - start);
    m_selectionPreview = false;
    m_previewBounds.clear();
    m_previewPage = -1;
    m_dragging = false;
    viewport()->update();
    if (hasSelection()) {
        notify();
    }
}

void PdfSelectionView::zoomBy(qreal factor)
{
    // FitToWidth/FitInView keep zoomFactor at 1.0 while the page is scaled
    // to the viewport. Convert the current on-screen scale to a Custom
    // factor first, so the first Ctrl+= step grows from what is visible.
    qreal base = zoomFactor();
    if (zoomMode() != QPdfView::ZoomMode::Custom) {
        QPdfDocument *doc = document();
        const int page = pageNavigator() ? pageNavigator()->currentPage() : 0;
        const QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
        const qreal dpi = scr ? scr->logicalDotsPerInch() / 72.0 : 1.0;
        if (doc && page >= 0 && page < doc->pageCount() && dpi > 0) {
            const QRectF rect = pageRect(page);
            const QSizeF points = doc->pagePointSize(page);
            if (!rect.isEmpty() && !points.isEmpty()) {
                base = rect.width() / (points.width() * dpi);
            }
        }
    }
    setZoomMode(QPdfView::ZoomMode::Custom);
    setZoomFactor(qBound<qreal>(0.1, base * factor, 10.0));
}

void PdfSelectionView::selectAllOnPage()
{
    if (!document()) {
        return;
    }
    int page = pageAt(viewport()->rect().center());
    if (page < 0 && pageNavigator()) {
        page = pageNavigator()->currentPage();
    }
    if (page < 0 || page >= document()->pageCount()) {
        return;
    }
    const QString text = document()->getAllText(page).text();
    if (!text.isEmpty()) {
        selectSpanAtIndex(page, 0, int(text.size()));
    }
}

bool PdfSelectionView::pressInsideCurrentSpan(QPointF viewPoint) const
{
    if (!document() || m_selectionPage < 0) {
        return false;
    }
    if (pageAt(viewPoint) != m_selectionPage) {
        return false;
    }
    const QPointF point = toPagePoint(viewPoint, m_selectionPage);
    auto inside = [&point](const QPdfSelection &selection) {
        if (!selection.isValid()) {
            return false;
        }
        for (const QPolygonF &polygon : selection.bounds()) {
            if (polygon.boundingRect().adjusted(-3, -3, 3, 3).contains(point)) {
                return true;
            }
        }
        return false;
    };
    if (m_selection && inside(*m_selection)) {
        return true;
    }
    if (m_ocrHighlightPage == m_selectionPage) {
        for (const QRectF &box : m_ocrHighlightBoxes) {
            if (box.adjusted(-3, -3, 3, 3).contains(point)) return true;
        }
    }
    return m_highlight && m_highlightPage == m_selectionPage && inside(*m_highlight);
}

