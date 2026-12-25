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

bool LiquidView::isVisual(int index) const
{
    return m_blocks.at(index).recipe == QLatin1String("visual");
}

qreal LiquidView::measureColumn() const
{
    // The shared reading measure, scaled with zoom so a line keeps the same
    // words at any zoom.
    return Theme::ReadingColumnPx * m_zoom;
}

qreal LiquidView::columnWidth() const
{
    return qBound<qreal>(120, viewport()->width() - 2 * kMarginX, m_columnMeasure);
}

qreal LiquidView::columnLeft() const
{
    return qMax<qreal>(kMarginX, (viewport()->width() - columnWidth()) / 2);
}

QFont LiquidView::fontFor(const QString &kind) const
{
    if (kind == QLatin1String("code")) {
        QFont mono(Theme::CodeFamily);
        mono.setPointSizeF(Theme::UiPointSize * m_zoom);
        return mono;
    }
    QFont font(Theme::UiFamily, Theme::UiPointSize);
    font.setPointSizeF((font.pointSizeF() + 1.0) * m_zoom); // reading text, a touch larger
    if (kind == QLatin1String("heading")) {
        font.setWeight(QFont::DemiBold);
        font.setPointSizeF(font.pointSizeF() + 2.0 * m_zoom);
    } else if (kind == QLatin1String("caption")) {
        font.setItalic(true);
        font.setPointSizeF(font.pointSizeF() - 1.0 * m_zoom);
    } else if (kind == QLatin1String("note") || kind == QLatin1String("margin")) {
        font.setPointSizeF(font.pointSizeF() - 1.5 * m_zoom);
    }
    return font;
}

qreal LiquidView::marginTop(int index) const
{
    const QString &kind = m_blocks.at(index).kind;
    if (index == 0) return 0;
    if (kind == QLatin1String("heading")) return 14;
    if (kind == QLatin1String("code")) return 6;
    if (isVisual(index)) return 6;
    return 0;
}

// Figures may use the whole pane, not just the text column: a table
// squeezed to a reading measure is unreadable.
qreal LiquidView::visualWidth(int index) const
{
    const QRectF &box = m_blocks.at(index).box;
    const qreal room = qMax<qreal>(120, viewport()->width() - 24);
    return qMin(room, box.width() * 1.6 * m_zoom);
}

qreal LiquidView::visualHeight(int index) const
{
    const QRectF &box = m_blocks.at(index).box;
    if (box.width() <= 0 || box.height() <= 0) return 120;
    return visualWidth(index) * box.height() / box.width();
}

QRectF LiquidView::visualArea(int index, qreal top) const
{
    const qreal w = visualWidth(index);
    return QRectF((viewport()->width() - w) / 2, top, w, m_heights.at(index));
}

void LiquidView::setZoom(qreal zoom)
{
    zoom = qBound<qreal>(0.6, zoom, 2.5);
    if (qFuzzyCompare(zoom, m_zoom)) return;
    m_zoom = zoom;
    QSettings().setValue(QStringLiteral("liquid/zoom"), m_zoom);
    m_columnMeasure = measureColumn();
    m_metrics.clear();
    m_width = -1; // forces new layouts and crops at the new size
    relayout();
    viewport()->update();
}

qreal LiquidView::estimateHeight(int index) const
{
    if (isVisual(index)) return visualHeight(index);
    const QString &kind = m_blocks.at(index).kind;
    auto metrics = m_metrics.constFind(kind);
    if (metrics == m_metrics.cend()) {
        const QFontMetricsF fm(fontFor(kind));
        metrics = m_metrics.insert(kind, {fm.averageCharWidth(), fm.lineSpacing()});
    }
    const qreal textWidth = metrics.value().first * m_blocks.at(index).text.size();
    const qreal lines = std::max<qreal>(1, std::ceil(textWidth / columnWidth()));
    return lines * metrics.value().second;
}

// Display text of a block, made once. Spaces QtPdf dropped (recorded by the
// extractor as displaySpaces) are inserted here, with a source<->display
// offset map so selection, marks and anchors stay on the exact page text.
const QString &LiquidView::display(int index) const
{
    QString &shown = m_display[index];
    if (!shown.isNull()) return shown;
    const SourceBlock &block = m_blocks.at(index);
    const QString base = displayText(block.text, block.kind == QLatin1String("code"),
                                     block.recipe == QLatin1String("ocr"));
    if (block.displaySpaces.isEmpty()) {
        shown = base;
        return shown;
    }
    QVector<int> toDisplay(base.size() + 1);
    QVector<int> toSource;
    toSource.reserve(base.size() + block.displaySpaces.size() + 1);
    QString out;
    out.reserve(base.size() + block.displaySpaces.size());
    int next = 0;
    for (int i = 0; i <= base.size(); ++i) {
        while (next < block.displaySpaces.size() && block.displaySpaces.at(next) == i) {
            toSource.append(i);
            out.append(QLatin1Char(' '));
            ++next;
        }
        toDisplay[i] = int(out.size());
        if (i < base.size()) {
            toSource.append(i);
            out.append(base.at(i));
        }
    }
    toSource.append(int(base.size()));
    m_toDisplay.insert(index, toDisplay);
    m_toSource.insert(index, toSource);
    shown = out;
    return shown;
}

int LiquidView::toDisplay(int index, int offset) const
{
    display(index);
    auto it = m_toDisplay.constFind(index);
    if (it == m_toDisplay.cend()) return offset;
    return it.value().at(qBound(0, offset, int(it.value().size()) - 1));
}

int LiquidView::toSource(int index, int offset) const
{
    display(index);
    auto it = m_toSource.constFind(index);
    if (it == m_toSource.cend()) return offset;
    return it.value().at(qBound(0, offset, int(it.value().size()) - 1));
}

QTextLayout *LiquidView::layout(int index) const
{
    auto it = m_layouts.constFind(index);
    if (it != m_layouts.cend()) return it.value();
    if (m_layouts.size() >= kMaxLayouts) {
        qDeleteAll(m_layouts);
        m_layouts.clear();
    }
    auto *layout = new QTextLayout(display(index), fontFor(m_blocks.at(index).kind));
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout->setTextOption(option);
    layout->setCacheEnabled(true);
    layout->beginLayout();
    qreal y = 0;
    const qreal width = columnWidth();
    for (;;) {
        QTextLine line = layout->createLine();
        if (!line.isValid()) break;
        line.setLineWidth(width);
        line.setPosition(QPointF(0, y));
        y += line.height();
    }
    layout->endLayout();
    m_layouts.insert(index, layout);
    return layout;
}

void LiquidView::measure(int index)
{
    if (m_exact.at(index)) return;
    if (isVisual(index)) {
        m_heights[index] = visualHeight(index);
    } else {
        QTextLayout *l = layout(index);
        const int count = l->lineCount();
        m_heights[index] = count > 0 ? l->lineAt(count - 1).y() + l->lineAt(count - 1).height()
                                     : QFontMetricsF(fontFor(m_blocks.at(index).kind)).lineSpacing();
    }
    m_exact[index] = 1;
}

void LiquidView::rebuildTops()
{
    m_tops.resize(m_blocks.size() + 1);
    qreal y = kMarginY;
    for (int i = 0; i < m_blocks.size(); ++i) {
        m_tops[i] = y;
        y += marginTop(i) + m_heights.at(i) + kBlockGap;
    }
    m_tops[m_blocks.size()] = y + kMarginY;
    const int maximum = qMax(0, int(std::ceil(m_tops.last())) - viewport()->height());
    // Restore, not clear: callers that are themselves adjusting (holding the
    // reading position) must stay so, or their scroll looks like the user's.
    const bool adjusting = m_adjusting;
    m_adjusting = true;
    verticalScrollBar()->setRange(0, maximum);
    verticalScrollBar()->setPageStep(viewport()->height());
    m_adjusting = adjusting;
}

int LiquidView::indexAtY(qreal y) const
{
    if (m_blocks.isEmpty()) return -1;
    // Last block whose top is <= y.
    auto it = std::upper_bound(m_tops.cbegin(), m_tops.cbegin() + m_blocks.size(), y);
    const int index = int(it - m_tops.cbegin()) - 1;
    return qBound(0, index, int(m_blocks.size()) - 1);
}

int LiquidView::exactCount() const
{
    return int(std::count(m_exact.cbegin(), m_exact.cend(), char(1)));
}


QPair<int, int> LiquidView::topTextPosition() const
{
    if (m_blocks.isEmpty()) return {-1, -1};
    const qreal y = verticalScrollBar()->value();
    const int index = indexAtY(y);
    if (isVisual(index)) return {index, -1};
    const qreal localY = y - textTop(index);
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (localY < line.y() + line.height() || i == l->lineCount() - 1) return {index, line.textStart()};
    }
    return {index, 0};
}

void LiquidView::captureHold()
{
    // The reading position as content, not pixels: the first character on
    // the top line (or a fraction of a figure). Held for a whole resize
    // drag, so per-event rounding never accumulates; a user scroll drops it.
    m_hold = {};
    if (m_blocks.isEmpty() || m_tops.size() != m_blocks.size() + 1) return;
    const qreal y = verticalScrollBar()->value();
    const int index = indexAtY(y);
    m_hold.block = index;
    const qreal localY = y - textTop(index);
    if (localY < 0 || isVisual(index)) {
        // In the margin above the block, or inside a figure.
        m_hold.above = localY;
        m_hold.fraction = isVisual(index) && m_heights.at(index) > 0 ? localY / m_heights.at(index) : 0;
        return;
    }
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (localY < line.y() + line.height() || i == l->lineCount() - 1) {
            m_hold.character = line.textStart();
            m_hold.fraction = line.height() > 0 ? (localY - line.y()) / line.height() : 0;
            return;
        }
    }
}

qreal LiquidView::heldScroll()
{
    const int index = m_hold.block;
    measure(index); // exact height for the held block before placing it
    rebuildTops();
    if (isVisual(index)) return textTop(index) + m_hold.fraction * m_heights.at(index);
    if (m_hold.character < 0) return textTop(index) + m_hold.above;
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (m_hold.character < line.textStart() + line.textLength() || i == l->lineCount() - 1) {
            // Whole pixels that stay on this line: rounding a spot near
            // its bottom must not tip the view onto the next line.
            const qreal top = textTop(index) + line.y();
            const qreal low = std::ceil(top);
            const qreal high = std::max(low, std::ceil(top + line.height()) - 1);
            return qBound(low, qreal(qRound(top + m_hold.fraction * line.height())), high);
        }
    }
    return textTop(index);
}

void LiquidView::relayout()
{
    // Keyed on the viewport width: figures use the whole pane, so they
    // change size even when the text column is at its maximum.
    const qreal width = viewport()->width();
    if (m_hold.block < 0 || m_hold.block >= m_blocks.size()) captureHold();
    if (width != m_width) {
        m_width = width;
        qDeleteAll(m_layouts);
        m_layouts.clear();
        m_crops.clear();
        m_cropRequested.clear();
        m_pendingCrops.clear();
        m_heights.resize(m_blocks.size());
        m_exact.fill(0, m_blocks.size());
        for (int i = 0; i < m_blocks.size(); ++i) m_heights[i] = estimateHeight(i);
    }
    rebuildTops();
    if (m_hold.block >= 0 && m_hold.block < m_blocks.size()) {
        m_adjusting = true;
        verticalScrollBar()->setValue(qRound(heldScroll()));
        m_adjusting = false;
    }
    makeVisibleExact();
    m_refineCursor = 0;
    if (exactCount() < m_blocks.size()) m_refineTimer->start();
}

void LiquidView::makeVisibleExact()
{
    if (m_blocks.isEmpty()) return;
    const qreal scroll = verticalScrollBar()->value();
    const int first = indexAtY(scroll);
    const qreal anchorOffset = scroll - m_tops.at(first);
    bool changed = false;
    // Measure from the top block until the viewport (plus a screen) is
    // covered by exact heights.
    qreal covered = 0;
    for (int i = first; i < m_blocks.size() && covered < viewport()->height() * 2; ++i) {
        if (!m_exact.at(i)) {
            const qreal before = m_heights.at(i);
            measure(i);
            changed = changed || before != m_heights.at(i);
        }
        covered += marginTop(i) + m_heights.at(i) + kBlockGap;
    }
    if (changed) {
        rebuildTops();
        m_adjusting = true;
        verticalScrollBar()->setValue(m_hold.block >= 0 ? qRound(heldScroll())
                                                        : int(m_tops.at(first) + anchorOffset));
        m_adjusting = false;
    }
}

void LiquidView::refineSome()
{
    if (m_blocks.isEmpty()) return;
    QElapsedTimer timer;
    timer.start();
    const qreal scroll = verticalScrollBar()->value();
    const int anchor = indexAtY(scroll);
    const qreal anchorOffset = scroll - m_tops.at(anchor);
    bool changed = false;
    while (m_refineCursor < m_blocks.size() && timer.elapsed() < kRefineBudgetMs) {
        const int i = m_refineCursor++;
        if (m_exact.at(i)) continue;
        const qreal before = m_heights.at(i);
        measure(i);
        // Layouts made only for measuring off-screen blocks are not kept.
        if (!isVisual(i) && (i < anchor - 5 || i > anchor + 60)) delete m_layouts.take(i);
        changed = changed || before != m_heights.at(i);
    }
    if (changed) {
        rebuildTops();
        m_adjusting = true;
        verticalScrollBar()->setValue(m_hold.block >= 0 ? qRound(heldScroll())
                                                        : int(m_tops.at(anchor) + anchorOffset));
        m_adjusting = false;
        viewport()->update();
    }
    if (m_refineCursor < m_blocks.size()) m_refineTimer->start();
}

