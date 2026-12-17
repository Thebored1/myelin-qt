#include "liquidview.h"

#include "pdfiumlib.h"
#include "theme.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSettings>
#include <QWheelEvent>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

#include "liquidview_p.h"

using namespace LiquidDetail;

void LiquidView::setAnchorHighlight(const QByteArray &blockId, int start, int end,
                                    const QColor &color)
{
    setHighlights({Mark{blockId, start, end, color}}, false);
}

void LiquidView::setTransientHighlight(const QByteArray &blockId, int start, int end,
                                       const QColor &color)
{
    setHighlights({Mark{blockId, start, end, color}}, true);
}

void LiquidView::setHighlights(const QVector<Mark> &marks, bool transient)
{
    m_highlights = marks;
    m_highlightTransient = transient;
    viewport()->update();
}

void LiquidView::clearAnchorHighlight()
{
    m_highlights.clear();
    m_highlightTransient = false;
    viewport()->update();
}

void LiquidView::setMarks(const QVector<Mark> &marks)
{
    m_markList = marks;
    m_marks.clear();
    for (const Mark &mark : marks) {
        const int index = m_indexById.value(mark.blockId, -1);
        if (index >= 0) m_marks[index].append(mark);
    }
    viewport()->update();
}

void LiquidView::scrollToSpan(const QByteArray &blockId, int start)
{
    const int index = m_indexById.value(blockId, -1);
    if (index < 0) return;
    // Make the target and what precedes it on screen exact first, so the
    // scroll lands where the text really is.
    for (int i = qMax(0, index - 3); i <= index; ++i) measure(i);
    rebuildTops();
    qreal y = textTop(index);
    if (!isVisual(index)) {
        QTextLayout *l = layout(index);
        for (int i = 0; i < l->lineCount(); ++i) {
            const QTextLine line = l->lineAt(i);
            if (toDisplay(index, start) < line.textStart() + line.textLength()) {
                y += line.y();
                break;
            }
        }
    }
    verticalScrollBar()->setValue(int(y - viewport()->height() / 3.0));
    viewport()->update();
}

LiquidView::Position LiquidView::topPosition() const
{
    Position position;
    if (m_blocks.isEmpty()) return position;
    const qreal scroll = verticalScrollBar()->value();
    const int index = indexAtY(scroll);
    const SourceBlock &block = m_blocks.at(index);
    const qreal height = qMax<qreal>(1, m_tops.at(index + 1) - m_tops.at(index));
    const qreal fraction = qBound<qreal>(0, (scroll - m_tops.at(index)) / height, 1);
    position.page = block.page;
    position.y = block.box.top() + fraction * block.box.height();
    return position;
}

void LiquidView::scrollToPosition(const Position &position)
{
    m_hold = {}; // a jump: hold the new place on the next resize
    if (position.page < 0 || m_blocks.isEmpty()) return;
    int target = -1;
    for (int i = 0; i < m_blocks.size(); ++i) {
        const SourceBlock &block = m_blocks.at(i);
        if (block.page < position.page) continue;
        if (block.page > position.page || block.box.bottom() >= position.y) {
            target = i;
            break;
        }
    }
    if (target < 0) target = int(m_blocks.size()) - 1;
    for (int i = qMax(0, target - 3); i <= target; ++i) measure(i);
    rebuildTops();
    m_adjusting = true;
    verticalScrollBar()->setValue(int(m_tops.at(target)));
    m_adjusting = false;
    makeVisibleExact();
    viewport()->update();
}

void LiquidView::setSelection(int anchorBlock, int anchorOffset, int focusBlock, int focusOffset)
{
    m_cropBlock = -1;
    m_cropSelecting = false;
    m_selAnchorBlock = anchorBlock;
    m_selAnchorOffset = anchorOffset;
    m_selFocusBlock = focusBlock;
    m_selFocusOffset = focusOffset;
    viewport()->update();
    emit selectionChanged();
}

void LiquidView::clearSelection()
{
    m_selAnchorBlock = m_selFocusBlock = -1;
    m_selAnchorOffset = m_selFocusOffset = 0;
    m_selecting = false;
    clearCropSelection();
    viewport()->update();
}

void LiquidView::selectSpan(const QByteArray &blockId, int start, int end)
{
    selectSpans({Mark{blockId, start, end, QColor()}});
}

void LiquidView::selectSpans(const QVector<Mark> &spans)
{
    int first = -1;
    int last = -1;
    int firstOffset = 0;
    int lastOffset = 0;
    for (const Mark &span : spans) {
        const int index = m_indexById.value(span.blockId, -1);
        if (index < 0 || isVisual(index)) continue;
        const int size = int(m_blocks.at(index).text.size());
        const int start = qBound(0, span.start, size);
        const int end = qBound(start, span.end, size);
        if (end <= start) continue;
        if (first < 0 || index < first) {
            first = index;
            firstOffset = start;
        }
        if (last < 0 || index > last) {
            last = index;
            lastOffset = end;
        }
        if (index == first) firstOffset = qMin(firstOffset, start);
        if (index == last) lastOffset = qMax(lastOffset, end);
    }
    if (first < 0) {
        clearSelection();
        return;
    }
    setSelection(first, firstOffset, last, lastOffset);
}

QPair<int, int> LiquidView::findStep(const QString &query, int direction)
{
    if (query.isEmpty()) {
        clearFind();
        return {-1, 0};
    }
    if (query != m_findQuery) {
        // In memory, once per query: a 1000-block paper is ~1 ms.
        m_findQuery = query;
        m_findMatches.clear();
        m_findBlocks.clear();
        for (int i = 0; i < m_blocks.size() && m_findMatches.size() < 5000; ++i) {
            if (isVisual(i)) continue;
            const QString &text = m_blocks.at(i).text;
            for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive); at >= 0;
                 at = text.indexOf(query, at + query.size(), Qt::CaseInsensitive)) {
                m_findMatches.append({m_blocks.at(i).id, int(at), int(at + query.size()), QColor()});
                m_findBlocks.append(i);
            }
        }
        // Typing refines: stay on the block in view, else the first match
        // at or after the top of the view.
        const int from = m_findIndex >= 0 && m_findIndex < m_findBlocks.size()
            ? m_findBlocks.at(m_findIndex)
            : (m_blocks.isEmpty() ? 0 : indexAtY(verticalScrollBar()->value()));
        m_findIndex = -1;
        for (int k = 0; k < m_findBlocks.size(); ++k) {
            if (m_findBlocks.at(k) >= from) {
                m_findIndex = k;
                break;
            }
        }
        if (m_findIndex < 0 && !m_findMatches.isEmpty()) m_findIndex = 0;
    } else if (!m_findMatches.isEmpty()) {
        const int n = int(m_findMatches.size());
        m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : direction > 0 ? 1 : 0)) % n;
    }
    if (m_findMatches.isEmpty()) {
        m_findIndex = -1;
        m_highlights.clear();
        clearSelection();
        viewport()->update();
        return {-1, 0};
    }
    QColor all = Theme::Warning; // amber, as in browsers; the current one stronger
    all.setAlpha(60);
    QColor current = Theme::Warning;
    current.setAlpha(150);
    QVector<Mark> marks = m_findMatches;
    for (Mark &mark : marks) mark.color = all;
    marks[m_findIndex].color = current;
    // The current match last: highlights paint in order, it stays on top.
    marks.append(marks.at(m_findIndex));
    setHighlights(marks, true);
    const Mark &hit = m_findMatches.at(m_findIndex);
    selectSpan(hit.blockId, hit.start, hit.end);
    scrollToSpan(hit.blockId, hit.start);
    return {m_findIndex, int(m_findMatches.size())};
}

void LiquidView::clearFind()
{
    m_findQuery.clear();
    m_findMatches.clear();
    m_findBlocks.clear();
    m_findIndex = -1;
}


bool LiquidView::hasSelection() const
{
    if (hasCropSelection()) return true;
    return m_selAnchorBlock >= 0 && m_selFocusBlock >= 0
        && (m_selAnchorBlock != m_selFocusBlock || m_selAnchorOffset != m_selFocusOffset);
}

QString LiquidView::selectedText() const
{
    if (hasCropSelection()) return cropSelectedText();
    QStringList parts;
    for (const SelectionSpan &span : selectionSpans()) {
        // What the reader sees, spaces included: soft hyphens and the
        // zero-width marks go, code line breaks come back as newlines.
        const int index = m_indexById.value(span.blockId);
        const int from = toDisplay(index, span.blockStart);
        const int to = toDisplay(index, span.blockEnd);
        parts.append(display(index).mid(from, to - from).remove(QChar(0x200B)).remove(QChar(0x00AD))
                         .replace(QChar(QChar::LineSeparator), QLatin1Char('\n')));
    }
    return parts.join(QStringLiteral("\n\n"));
}

QVector<LiquidView::SelectionSpan> LiquidView::selectionSpans() const
{
    QVector<SelectionSpan> spans;
    int firstBlock = -1, firstOffset = 0, lastBlock = -1, lastOffset = 0;
    if (!orderedSelection(&firstBlock, &firstOffset, &lastBlock, &lastOffset)) return spans;
    for (int i = firstBlock; i <= lastBlock; ++i) {
        if (isVisual(i)) continue;
        const SourceBlock &block = m_blocks.at(i);
        int start = (i == firstBlock) ? firstOffset : 0;
        int end = (i == lastBlock) ? lastOffset : int(block.text.size());
        // No leading/trailing whitespace in a quote.
        while (start < end && block.text.at(start).isSpace()) ++start;
        while (end > start && block.text.at(end - 1).isSpace()) --end;
        if (end <= start) continue;
        SelectionSpan span;
        span.blockId = block.id;
        span.blockStart = start;
        span.blockEnd = end;
        span.page = block.page;
        span.pageStart = block.textStart + start;
        span.pageEnd = block.textStart + end;
        span.text = block.text.mid(start, end - start);
        spans.append(span);
    }
    return spans;
}

bool LiquidView::orderedSelection(int *firstBlock, int *firstOffset, int *lastBlock,
                                  int *lastOffset) const
{
    if (m_selAnchorBlock < 0 || m_selFocusBlock < 0
        || (m_selAnchorBlock == m_selFocusBlock && m_selAnchorOffset == m_selFocusOffset)) {
        return false; // no text selection (a crop selection has no block offsets)
    }
    if (m_selAnchorBlock < m_selFocusBlock
        || (m_selAnchorBlock == m_selFocusBlock && m_selAnchorOffset <= m_selFocusOffset)) {
        *firstBlock = m_selAnchorBlock;
        *firstOffset = m_selAnchorOffset;
        *lastBlock = m_selFocusBlock;
        *lastOffset = m_selFocusOffset;
    } else {
        *firstBlock = m_selFocusBlock;
        *firstOffset = m_selFocusOffset;
        *lastBlock = m_selAnchorBlock;
        *lastOffset = m_selAnchorOffset;
    }
    return *lastBlock < m_blocks.size();
}

bool LiquidView::positionAt(const QPointF &viewPoint, int *blockIndex, int *offset) const
{
    if (m_blocks.isEmpty()) return false;
    const qreal y = viewPoint.y() + verticalScrollBar()->value();
    int index = indexAtY(y);
    // Between blocks: the gap belongs to the end of the block above.
    *blockIndex = index;
    if (isVisual(index)) {
        *offset = 0;
        return true;
    }
    QTextLayout *l = layout(index);
    const qreal localY = y - textTop(index);
    if (localY < 0) {
        *offset = 0;
        return true;
    }
    QTextLine line;
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine candidate = l->lineAt(i);
        if (localY < candidate.y() + candidate.height()) {
            line = candidate;
            break;
        }
    }
    if (!line.isValid()) {
        *offset = int(m_blocks.at(index).text.size());
        return true;
    }
    const int position = toSource(index, line.xToCursor(viewPoint.x() - columnLeft()));
    *offset = qBound(0, position, int(m_blocks.at(index).text.size()));
    return true;
}

void LiquidView::drawSpan(QPainter *painter, int index, QTextLayout *l, qreal x, qreal y,
                          int start, int end, const QColor &color) const
{
    if (start < 0 || end <= start) return;
    start = toDisplay(index, start);
    end = toDisplay(index, end);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        const int lineStart = line.textStart();
        const int lineEnd = lineStart + line.textLength();
        const int from = qMax(start, lineStart);
        const int to = qMin(end, lineEnd);
        if (to <= from) continue;
        const qreal x1 = line.cursorToX(from);
        const qreal x2 = line.cursorToX(to);
        painter->drawRoundedRect(QRectF(x + x1, y + line.y(), qMax<qreal>(2, x2 - x1), line.height()),
                                 2, 2);
    }
}

void LiquidView::selectAll()
{
    int first = -1;
    int last = -1;
    for (int i = 0; i < m_blocks.size(); ++i) {
        if (isVisual(i)) continue;
        if (first < 0) first = i;
        last = i;
    }
    if (first >= 0) {
        setSelection(first, 0, last, int(m_blocks.at(last).text.size()));
    }
}

