#include "pdfselectionview.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QScreen>
#include <QScrollBar>

namespace {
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
} // namespace

PdfSelectionView::PdfSelectionView(QWidget *parent)
    : QPdfView(parent)
{
    setMouseTracking(true);
    // QPdfView fills around pages with the Dark role; match the pane surface.
    QPalette pal = palette();
    pal.setColor(QPalette::Dark, QColor(0x1e, 0x1e, 0x1e));
    pal.setColor(QPalette::Window, QColor(0x1e, 0x1e, 0x1e));
    setPalette(pal);
    viewport()->setPalette(pal);
    viewport()->setCursor(Qt::IBeamCursor);
    setFocusPolicy(Qt::StrongFocus);
    connect(this, &QPdfView::documentChanged, this, [this] {
        clearSelection();
        clearHighlight();
        m_marks.clear();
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

void PdfSelectionView::ensureLayout() const
{
    QPdfDocument *doc = document();
    const int pages = doc ? doc->pageCount() : 0;
    const int mode = int(zoomMode()) * 2 + int(pageMode());
    if (m_layoutDoc == doc && m_layoutPages == pages && m_layoutViewport == viewport()->size()
        && m_layoutZoom == zoomFactor() && m_layoutMode == mode) {
        return;
    }
    m_layoutDoc = doc;
    m_layoutPages = pages;
    m_layoutViewport = viewport()->size();
    m_layoutZoom = zoomFactor();
    m_layoutMode = mode;
    m_layout.clear();
    if (!doc) {
        return;
    }
    const QMargins margins = documentMargins();
    QVector<QSizeF> sizes;
    qreal totalWidth = 0;
    for (int i = 0; i < pages; ++i) {
        sizes.append(scaledPageSize(this, i));
        totalWidth = qMax(totalWidth, sizes.last().width());
    }
    totalWidth += margins.left() + margins.right();
    const qreal centre = totalWidth < viewport()->width() ? (viewport()->width() - totalWidth) / 2 : 0;
    qreal y = margins.top();
    for (int i = 0; i < pages; ++i) {
        const QSizeF size = sizes.at(i);
        m_layout.append(QRectF(QPointF((totalWidth - size.width()) / 2 + centre, y), size));
        if (pageMode() == QPdfView::PageMode::MultiPage) {
            y += size.height() + pageSpacing();
        }
    }
}

QRectF PdfSelectionView::pageRect(int page) const
{
    ensureLayout();
    if (page < 0 || page >= m_layout.size()) {
        return {};
    }
    return m_layout.at(page).translated(-horizontalScrollBar()->value(),
                                        -verticalScrollBar()->value());
}

int PdfSelectionView::pageAt(QPointF viewPoint) const
{
    QPdfDocument *doc = document();
    if (!doc) {
        return -1;
    }
    const int count = doc->pageCount();
    if (pageMode() == QPdfView::PageMode::SinglePage) {
        const int page = pageNavigator() ? pageNavigator()->currentPage() : 0;
        return pageRect(page).contains(viewPoint) ? page : -1;
    }
    for (int page = 0; page < count; ++page) {
        const QRectF rect = pageRect(page);
        if (viewPoint.y() < rect.top()) {
            return -1; // in the gap above this page
        }
        if (rect.contains(viewPoint)) {
            return page;
        }
    }
    return -1;
}

QPointF PdfSelectionView::toPagePoint(QPointF viewPoint, int page) const
{
    const QRectF rect = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (rect.isEmpty() || points.isEmpty()) {
        return {};
    }
    const qreal sx = points.width() / rect.width();
    const qreal sy = points.height() / rect.height();
    QPointF p((viewPoint.x() - rect.left()) * sx, (viewPoint.y() - rect.top()) * sy);
    p.setX(qBound<qreal>(0, p.x(), points.width()));
    p.setY(qBound<qreal>(0, p.y(), points.height()));
    return p;
}

void PdfSelectionView::clearSelection()
{
    m_selectionPage = -1;
    m_selection.reset();
    viewport()->update();
}

void PdfSelectionView::setHighlight(int page, int start, int length, const QColor &color,
                                    bool transient)
{
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        clearHighlight();
        return;
    }
    m_highlightPage = page;
    m_highlight = document()->getSelectionAtIndex(page, start, length);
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
        for (const Mark &mark : marks) {
            if (mark.page >= 0 && mark.page < document()->pageCount() && mark.length > 0) {
                if (const auto selection = selectionAt(mark.page, mark.start, mark.length)) {
                    m_marks.append({mark.page, *selection, mark.color});
                }
            }
        }
    }
    viewport()->update();
}

void PdfSelectionView::clearHighlight()
{
    m_highlightPage = -1;
    m_highlight.reset();
    m_highlightTransient = false;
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
    m_dragging = false;
    viewport()->update();
    notify();
}

void PdfSelectionView::paintSelection(QPainter &painter, int page,
                                      const QPdfSelection &selection,
                                      const QColor &color) const
{
    const QRectF rect = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (rect.isEmpty() || points.isEmpty()) {
        return;
    }
    QTransform transform;
    transform.translate(rect.left(), rect.top());
    transform.scale(rect.width() / points.width(), rect.height() / points.height());
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    for (const QPolygonF &polygon : selection.bounds()) {
        // Glyph boxes are tight; pad a little so it reads as a highlighter.
        painter.drawRoundedRect(transform.map(polygon).boundingRect().adjusted(-1, -2, 1, 2), 2, 2);
    }
}

void PdfSelectionView::paintEvent(QPaintEvent *event)
{
    QPdfView::paintEvent(event);
    if (!document()) {
        return;
    }
    QPainter painter(viewport());
    painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    for (const PlacedMark &mark : std::as_const(m_marks)) {
        paintSelection(painter, mark.page, mark.selection, mark.color);
    }
    if (m_highlightPage >= 0 && m_highlight && m_highlight->isValid()) {
        paintSelection(painter, m_highlightPage, *m_highlight, m_highlightColor);
    }
    if (hasSelection()) {
        QColor color = palette().color(QPalette::Highlight);
        color.setAlpha(110);
        paintSelection(painter, m_selectionPage, *m_selection, color);
    }
}

void PdfSelectionView::updateSelection(QPointF to)
{
    if (m_selectionPage < 0) {
        return;
    }
    const QPointF start = toPagePoint(m_press, m_selectionPage);
    const QPointF end = toPagePoint(to, m_selectionPage);
    m_selection = document()->getSelection(m_selectionPage, start, end);
    viewport()->update();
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
    return m_highlight && m_highlightPage == m_selectionPage && inside(*m_highlight);
}

void PdfSelectionView::mousePressEvent(QMouseEvent *event)
{
    const bool insideSpan = pressInsideCurrentSpan(event->position());
    m_pressedInsideSpan = insideSpan;
    if (!insideSpan) {
        // A transient paragraph highlight is a search result, not a mark:
        // clicking anywhere else in the page removes it.
        if (m_selection) {
            clearSelection();
        }
        const bool wasTransient = m_highlightTransient;
        if (wasTransient) {
            clearHighlight();
        }
        if (wasTransient && m_transientCleared) {
            m_transientCleared();
        }
    }
    if (event->button() != Qt::LeftButton || !document()) {
        QPdfView::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    m_press = event->position();
    m_selectionPage = pageAt(m_press);
    if (!insideSpan) {
        m_selection.reset();
    }
    m_dragging = m_selectionPage >= 0;
    viewport()->update();
}

void PdfSelectionView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragging) {
        m_queuedPoint = event->position();
        if (!m_selectionQueued) {
            m_selectionQueued = true;
            QMetaObject::invokeMethod(this, [this] {
                m_selectionQueued = false;
                if (m_dragging) {
                    updateSelection(m_queuedPoint);
                }
            }, Qt::QueuedConnection);
        }
        return;
    }
    QPdfView::mouseMoveEvent(event);
}

void PdfSelectionView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_dragging) {
        QPdfView::mouseReleaseEvent(event);
        return;
    }
    m_dragging = false;
    if ((event->position() - m_press).manhattanLength() < 3) {
        if (!m_pressedInsideSpan) {
            clearSelection();
            if (m_highlightTransient) {
                clearHighlight();
            }
        }
        return;
    }
    updateSelection(event->position());
    if (hasSelection() && !m_selection->text().isEmpty()) {
        notify();
    }
}

void PdfSelectionView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const int page = pageAt(event->position());
    if (page < 0 || !document()) {
        return;
    }
    // Expand the character under the pointer to a whitespace-delimited word.
    const QString text = document()->getAllText(page).text();
    const QPointF point = toPagePoint(event->position(), page);
    const QPdfSelection hit = document()->getSelection(page, point, point + QPointF(1, 1));
    if (!hit.isValid() || text.isEmpty()) {
        return;
    }
    int start = qBound(0, hit.startIndex(), static_cast<int>(text.size()) - 1);
    int end = start;
    while (start > 0 && !text.at(start - 1).isSpace()) {
        --start;
    }
    while (end < text.size() && !text.at(end).isSpace()) {
        ++end;
    }
    if (end <= start) {
        return;
    }
    m_selectionPage = page;
    m_selection = document()->getSelectionAtIndex(page, start, end - start);
    m_dragging = false;
    viewport()->update();
    notify();
}

void PdfSelectionView::notify()
{
    if (m_callback) {
        m_callback(m_selection->text(), m_selection->startIndex(),
                   m_selection->endIndex(), m_selectionPage);
    }
}

void PdfSelectionView::copySelection() const
{
    if (hasSelection()) {
        QGuiApplication::clipboard()->setText(m_selection->text());
    }
}

void PdfSelectionView::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Copy)) {
        copySelection();
        return;
    }
    if (event->key() == Qt::Key_Escape && hasSelection()) {
        clearSelection();
        return;
    }
    QPdfView::keyPressEvent(event);
}

void PdfSelectionView::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    QAction *copy = menu.addAction(tr("Copy"));
    copy->setShortcut(QKeySequence::Copy);
    copy->setEnabled(hasSelection());
    QAction *pin = menu.addAction(tr("Pin quote as anchor"));
    pin->setEnabled(hasSelection() && m_pin);
    QAction *chosen = menu.exec(event->globalPos());
    if (chosen == copy) {
        copySelection();
    } else if (chosen == pin && m_pin) {
        m_pin();
    }
}
