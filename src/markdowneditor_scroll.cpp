#include "markdowneditor.h"
#include "markdowneditor_p.h"

#include "markdownrenderer.h"
#include "theme.h"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QKeySequence>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QTextTableCell>
#include <QWheelEvent>
#include <QSet>

using namespace MarkdownDetail;

void MarkdownEditor::followCaretInBlock()
{
    if (m_scrollBlocks.isEmpty() || m_rebuilding) return;
    const int position = textCursor().position();
    for (int i = 0; i < m_scrollBlocks.size(); ++i) {
        const ScrollBlock &block = m_scrollBlocks.at(i);
        if (!block.table || position < block.table->firstPosition()
            || position > block.table->lastPosition()) continue;
        if (scrollMaximum(block) <= 0.5) return;
        const QRect caret = cursorRect();
        const qreal left = blockX(block) + 8;
        const qreal right = blockX(block) + visibleWidth(block) - 16;
        if (caret.x() < left) scrollBlockBy(i, caret.x() - left);
        else if (caret.x() > right) scrollBlockBy(i, caret.x() - right);
        return;
    }
}


qreal MarkdownEditor::visibleColumn() const
{
    return qMin(m_columnWidth, qMax<qreal>(160, viewport()->width() - 48));
}

void MarkdownEditor::measureColumn()
{
    // A fixed reading measure in pixels, shared with the liquid view.
    m_columnWidth = Theme::ReadingColumnPx;
}

void MarkdownEditor::applyColumnLayout()
{
    const qreal base = 24;
    const qreal available = qMax<qreal>(160, viewport()->width() - 2 * base);
    m_columnInset = qMax<qreal>(0, (available - m_columnWidth) / 2);
    const qreal margin = base + m_columnInset;
    QTextFrameFormat format = document()->rootFrame()->frameFormat();
    if (!qFuzzyCompare(format.leftMargin(), margin)
        || !qFuzzyCompare(format.rightMargin(), margin)
        || !qFuzzyCompare(format.topMargin(), base)
        || !qFuzzyCompare(format.bottomMargin(), base)) {
        format.setLeftMargin(margin);
        format.setRightMargin(margin);
        format.setTopMargin(base);
        format.setBottomMargin(base);
        const bool rebuilding = m_rebuilding;
        m_rebuilding = true; // layout changes are not source edits
        document()->rootFrame()->setFrameFormat(format);
        m_rebuilding = rebuilding;
    }
}

QPointF MarkdownEditor::documentOffset() const
{
    const QTextBlock first = document()->firstBlock();
    if (!first.isValid()) return {};
    const QRectF firstRect = document()->documentLayout()->blockBoundingRect(first);
    const QRect firstCursor = cursorRect(QTextCursor(first));
    return QPointF(firstRect.x() - firstCursor.x(), firstRect.y() - firstCursor.y());
}

void MarkdownEditor::resizeEvent(QResizeEvent *event)
{
    QTextEdit::resizeEvent(event);
    if (m_columnWidth <= 0) measureColumn();
    applyColumnLayout();
    if (!m_rebuilding && !m_scrollBlocks.isEmpty()) applyScrollFormats();
    viewport()->update();
}

void MarkdownEditor::changeEvent(QEvent *event)
{
    QTextEdit::changeEvent(event);
    if (event->type() != QEvent::FontChange) return;
    measureColumn();
    if (!m_rebuilding && document() && !document()->isEmpty()) {
        rebuild();
    }
}

qreal MarkdownEditor::visibleWidth(const ScrollBlock &block) const
{
    // From the block's left edge (the text's left edge) to the pane's right.
    const qreal paneRight = qMax<qreal>(24 + 160, viewport()->width() - 24);
    return qMax<qreal>(40, paneRight - blockX(block));
}

qreal MarkdownEditor::scrollMaximum(const ScrollBlock &block) const
{
    return qMax<qreal>(0, block.width - visibleWidth(block));
}

qreal MarkdownEditor::blockX(const ScrollBlock &block) const
{
    // Tables and code start where the text starts and extend to the right;
    // past the pane's edge they scroll sideways (see visibleWidth()).
    Q_UNUSED(block);
    return 24 + m_columnInset;
}

qreal MarkdownEditor::scrollLeft(const ScrollBlock &block, qreal value) const
{
    // Table margin relative to the root frame's left edge (the column).
    return blockX(block) - 24 - m_columnInset - value;
}

QRectF MarkdownEditor::scrollBarRect(const ScrollBlock &block) const
{
    if (!block.table) return {};
    const QPointF offset = documentOffset();
    const QRectF frame = document()->documentLayout()->frameBoundingRect(block.table);
    // Keep the bar inside the band: for code, in the bottom padding under
    // the last line (the frame rect also spans the gap to the next block).
    qreal bottom = frame.translated(-offset).bottom();
    if (block.code) {
        const QTextTableCell cell = block.table->cellAt(0, 0);
        const QTextBlock last = document()->findBlock(cell.lastPosition());
        bottom = document()->documentLayout()->blockBoundingRect(last).bottom()
            - offset.y() + kCodePadding;
    }
    // The track spans what is visible of the block: text edge to pane edge.
    return QRectF(blockX(block), bottom - 4, visibleWidth(block), 4);
}

void MarkdownEditor::paintScrollBars(QPainter &painter)
{
    for (const ScrollBlock &block : std::as_const(m_scrollBlocks)) {
        const qreal maximum = scrollMaximum(block);
        if (maximum <= 0.5) continue;
        const QRectF track = scrollBarRect(block);
        if (!track.isValid() || !track.intersects(viewport()->rect())) continue;
        const qreal fraction = qBound<qreal>(0.08, visibleWidth(block) / qMax<qreal>(1, block.width), 1.0);
        const qreal thumbWidth = qMax<qreal>(12, track.width() * fraction);
        const qreal value = qBound<qreal>(0, m_hscroll.value(block.firstLine, 0), maximum);
        const qreal thumbX = track.left() + (track.width() - thumbWidth) * value / maximum;
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::Raised);
        painter.drawRoundedRect(track, 2, 2);
        painter.setBrush(Theme::BorderHi);
        painter.drawRoundedRect(QRectF(thumbX, track.top(), thumbWidth, track.height()), 2, 2);
    }
}

int MarkdownEditor::scrollBarAt(const QPoint &viewportPos) const
{
    for (int i = 0; i < m_scrollBlocks.size(); ++i) {
        if (scrollMaximum(m_scrollBlocks.at(i)) <= 0.5) continue;
        if (scrollBarRect(m_scrollBlocks.at(i)).adjusted(-2, -4, 2, 4).contains(viewportPos)) {
            return i;
        }
    }
    return -1;
}

int MarkdownEditor::scrollIndexAtPoint(const QPoint &viewportPos) const
{
    const QPointF documentPos = QPointF(viewportPos) + documentOffset();
    int best = -1;
    qreal bestTop = -1e9;
    for (int i = 0; i < m_scrollBlocks.size(); ++i) {
        const ScrollBlock &block = m_scrollBlocks.at(i);
        if (!block.table) continue;
        const QTextTableFormat format = block.table->format();
        const QRectF frame = document()->documentLayout()->frameBoundingRect(block.table)
                                 .adjusted(-2, format.topMargin() - 2, 2,
                                           2 - format.bottomMargin());
        // Adjacent tables overlap by the holder block's height. The one
        // whose top is lower is the one the pointer is visually on.
        if (frame.contains(documentPos) && frame.top() >= bestTop) {
            best = i;
            bestTop = frame.top();
        }
    }
    return best;
}

int MarkdownEditor::scrollBlockAt(const QPoint &viewportPos) const
{
    const int bar = scrollBarAt(viewportPos);
    return bar >= 0 ? bar : scrollIndexAtPoint(viewportPos);
}

QPointF MarkdownEditor::scrolledPoint(const QPointF &viewportPos) const
{
    const int index = scrollIndexAtPoint(viewportPos.toPoint());
    if (index < 0) return viewportPos;
    // The sideways shift is the table's layout margin, so QTextEdit's own
    // hit test already places the click: no correction (correcting again
    // put clicks one or more columns to the right).
    return viewportPos;
}

void MarkdownEditor::applyScrollFormats()
{
    const bool rebuilding = m_rebuilding;
    m_rebuilding = true; // table formats are not source edits
    // One edit block: every table format change becomes one relayout, not
    // one per table. Unchanged formats are not set at all.
    QTextCursor batch(document());
    batch.beginEditBlock();
    for (ScrollBlock &block : m_scrollBlocks) {
        if (!block.table) continue;
        fitTableColumns(block); // no-op unless the pane width changed the fit
        const qreal maximum = scrollMaximum(block);
        qreal value = qBound<qreal>(0, m_hscroll.value(block.firstLine, 0), maximum);
        if (maximum <= 0.5) value = 0;
        m_hscroll[block.firstLine] = value;
        const QTextTableFormat current = block.table->format();
        QTextTableFormat format = current;
        format.setWidth(QTextLength(QTextLength::FixedLength, block.width));
        format.setLeftMargin(scrollLeft(block, value));
        if (format != current) block.table->setFormat(format);
    }
    batch.endEditBlock();
    m_rebuilding = rebuilding;
}

void MarkdownEditor::scrollBlockBy(int index, qreal delta)
{
    if (index < 0 || index >= m_scrollBlocks.size()) return;
    ScrollBlock &block = m_scrollBlocks[index];
    const qreal maximum = scrollMaximum(block);
    if (maximum <= 0.5) return;
    qreal value = qBound<qreal>(0, m_hscroll.value(block.firstLine, 0) + delta, maximum);
    m_hscroll[block.firstLine] = value;
    QTextTableFormat format = block.table->format();
    format.setLeftMargin(scrollLeft(block, value));
    const bool rebuilding = m_rebuilding;
    m_rebuilding = true;
    block.table->setFormat(format);
    m_rebuilding = rebuilding;
    viewport()->update();
}

void MarkdownEditor::wheelEvent(QWheelEvent *event)
{
    // Only a horizontal gesture (or Shift+wheel) scrolls a table or code
    // block sideways; vertical scrolling over one always moves the page.
    const int index = scrollBlockAt(event->position().toPoint());
    if (index >= 0) {
        const bool shift = event->modifiers() & Qt::ShiftModifier;
        const QPoint pixels = event->pixelDelta();
        const QPoint angle = event->angleDelta();
        qreal delta = 0; // positive = reveal more on the right
        if (!pixels.isNull()) {
            if (qAbs(pixels.x()) > qAbs(pixels.y())) delta = -pixels.x();
            else if (shift) delta = -pixels.y();
        } else {
            if (qAbs(angle.x()) > qAbs(angle.y())) delta = -angle.x() / 120.0 * 60;
            else if (shift) delta = -angle.y() / 120.0 * 60;
        }
        if (!qFuzzyIsNull(delta)) {
            scrollBlockBy(index, delta);
            event->accept();
            return;
        }
    }
    QTextEdit::wheelEvent(event);
}

void MarkdownEditor::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const int index = scrollBarAt(event->position().toPoint());
        if (index >= 0) {
            m_scrollDrag = index;
            m_scrollDragStartX = event->position().x();
            m_scrollDragStartValue = m_hscroll.value(m_scrollBlocks.at(index).firstLine, 0);
            event->accept();
            return;
        }
    }
    const QPointF pos = scrolledPoint(event->position());
    if (pos != event->position()) {
        QMouseEvent adjusted(event->type(), pos, event->globalPosition(), event->button(),
                             event->buttons(), event->modifiers());
        QTextEdit::mousePressEvent(&adjusted);
        return;
    }
    QTextEdit::mousePressEvent(event);
}

void MarkdownEditor::mouseMoveEvent(QMouseEvent *event)
{
    if (m_scrollDrag >= 0 && m_scrollDrag < m_scrollBlocks.size()) {
        const ScrollBlock &block = m_scrollBlocks.at(m_scrollDrag);
        const QRectF track = scrollBarRect(block);
        const qreal maximum = scrollMaximum(block);
        const qreal thumb = qMax<qreal>(12, track.width() * qBound<qreal>(0.08, visibleWidth(block) / qMax<qreal>(1, block.width), 1.0));
        const qreal span = track.width() - thumb;
        if (span > 0) {
            const qreal delta = (event->position().x() - m_scrollDragStartX) / span * maximum;
            const qreal value = qBound<qreal>(0, m_scrollDragStartValue + delta, maximum);
            m_hscroll[block.firstLine] = value;
            QTextTableFormat format = block.table->format();
            format.setLeftMargin(scrollLeft(block, value));
            const bool rebuilding = m_rebuilding;
            m_rebuilding = true;
            block.table->setFormat(format);
            m_rebuilding = rebuilding;
            viewport()->update();
        }
        event->accept();
        return;
    }
    const QPointF pos = scrolledPoint(event->position());
    if (pos != event->position()) {
        QMouseEvent adjusted(event->type(), pos, event->globalPosition(), event->button(),
                             event->buttons(), event->modifiers());
        QTextEdit::mouseMoveEvent(&adjusted);
        return;
    }
    QTextEdit::mouseMoveEvent(event);
}

void MarkdownEditor::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_scrollDrag >= 0) {
        m_scrollDrag = -1;
        event->accept();
        return;
    }
    const QPointF pos = scrolledPoint(event->position());
    if (pos != event->position()) {
        QMouseEvent adjusted(event->type(), pos, event->globalPosition(), event->button(),
                             event->buttons(), event->modifiers());
        QTextEdit::mouseReleaseEvent(&adjusted);
        return;
    }
    QTextEdit::mouseReleaseEvent(event);
}

void MarkdownEditor::mouseDoubleClickEvent(QMouseEvent *event)
{
    const QPointF pos = scrolledPoint(event->position());
    if (pos != event->position()) {
        QMouseEvent adjusted(event->type(), pos, event->globalPosition(), event->button(),
                             event->buttons(), event->modifiers());
        QTextEdit::mouseDoubleClickEvent(&adjusted);
        return;
    }
    QTextEdit::mouseDoubleClickEvent(event);
}
