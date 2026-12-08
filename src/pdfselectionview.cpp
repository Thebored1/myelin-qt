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
    viewport()->setCursor(Qt::IBeamCursor);
    setFocusPolicy(Qt::StrongFocus);
    connect(this, &QPdfView::documentChanged, this, [this] {
        clearSelection();
        clearHighlight();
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

QRectF PdfSelectionView::pageRect(int page) const
{
    QPdfDocument *doc = document();
    if (!doc || page < 0 || page >= doc->pageCount()) {
        return {};
    }
    const QMargins margins = documentMargins();
    const bool multi = pageMode() == QPdfView::PageMode::MultiPage;
    const int first = multi ? 0 : page;
    qreal totalWidth = 0;
    qreal y = margins.top();
    QSizeF target;
    const int last = multi ? doc->pageCount() - 1 : page;
    for (int i = first; i <= last; ++i) {
        const QSizeF size = scaledPageSize(this, i);
        totalWidth = qMax(totalWidth, size.width());
        if (i < page) {
            y += size.height() + pageSpacing();
        } else if (i == page) {
            target = size;
        }
    }
    totalWidth += margins.left() + margins.right();
    qreal x = (totalWidth - target.width()) / 2;
    if (totalWidth < viewport()->width()) {
        x += (viewport()->width() - totalWidth) / 2;
    }
    return QRectF(QPointF(x - horizontalScrollBar()->value(),
                          y - verticalScrollBar()->value()),
                  target);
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

void PdfSelectionView::setHighlight(int page, int start, int length, const QColor &color)
{
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        clearHighlight();
        return;
    }
    m_highlightPage = page;
    m_highlight = document()->getSelectionAtIndex(page, start, length);
    m_highlightColor = color;
    viewport()->update();
}

void PdfSelectionView::clearHighlight()
{
    m_highlightPage = -1;
    m_highlight.reset();
    viewport()->update();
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
        painter.drawPolygon(transform.map(polygon));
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

void PdfSelectionView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !document()) {
        QPdfView::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    m_press = event->position();
    m_selectionPage = pageAt(m_press);
    m_selection.reset();
    m_dragging = m_selectionPage >= 0;
    viewport()->update();
}

void PdfSelectionView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragging) {
        updateSelection(event->position());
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
        clearSelection();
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
