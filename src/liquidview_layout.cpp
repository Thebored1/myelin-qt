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
#include <QRegularExpression>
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
        QFont code(Theme::CodeFamily);
        code.setPointSizeF(Theme::UiPointSize * m_zoom);
        return code;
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
    if (const Typeset *set = typeset(index)) return set->size.width();
    const QRectF &box = m_blocks.at(index).box;
    const qreal room = qMax<qreal>(120, viewport()->width() - 24);
    return qMin(room, box.width() * 1.6 * m_zoom);
}

qreal LiquidView::visualHeight(int index) const
{
    if (const Typeset *set = typeset(index)) return set->size.height();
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
    if (isVisual(index)) {
        // Setting formulas takes a moment each: exact when it is measured.
        if (m_typesetBlocks.contains(index)) return m_blocks.at(index).box.height() * 1.6 * m_zoom;
        return visualHeight(index);
    }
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
    // Contents and index lines keep their breaks.
    const bool lines = block.kind == QLatin1String("listing");
    const QString base = displayText(block.text, lines || block.kind == QLatin1String("code"),
                               block.recipe == QLatin1String("ocr"));
    const auto formulas = m_inlines.find(index);
    if (formulas != m_inlines.end()) {
        // Each formula is one hidden letter the layout makes room for.
        QVector<int> toDisplay(base.size() + 1);
        QVector<int> toSource;
        toSource.reserve(base.size() + 2);
        QString out;
        out.reserve(base.size() + 2);
        auto put = [&](QChar c, int source) {
            out.append(c);
            toSource.append(source);
        };
        int at = 0;
        // Spaces the page text lacks, outside formulas as without them.
        const QVector<int> &spaces = block.displaySpaces;
        int space = 0;
        auto letter = [&] {
            while (space < spaces.size() && spaces.at(space) < at) ++space;
            if (space < spaces.size() && spaces.at(space) == at && !out.isEmpty() && !out.back().isSpace()) {
                put(QLatin1Char(' '), at);
            }
            toDisplay[at] = int(out.size());
            put(base.at(at), at);
        };
        for (Inline &item : formulas.value()) {
            for (; at < item.start; ++at) letter();
            const bool added = item.start == item.end; // OCR read nothing there
            if (added && !out.isEmpty() && !out.back().isSpace()) put(QLatin1Char(' '), at);
            item.shown = int(out.size());
            for (; at < item.end; ++at) toDisplay[at] = int(out.size());
            put(QLatin1Char('x'), item.start);
            if (added && at < base.size() && base.at(at).isLetterOrNumber()) put(QLatin1Char(' '), at);
        }
        for (; at < base.size(); ++at) letter();
        toDisplay[base.size()] = int(out.size());
        toSource.append(int(base.size()));
        m_toDisplay.insert(index, toDisplay);
        m_toSource.insert(index, toSource);
        shown = out;
        return shown;
    }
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

// Lines of a table of contents: the space before the page number is stretched
// so that the numbers stand in one column (a right tab would do it, but Qt
// aligns it over line breaks), and chapter lines, set in capitals, stand out.
QList<QTextLayout::FormatRange> LiquidView::listingFormats(int index, const QFont &font) const
{
    static const QRegularExpression leader(QStringLiteral(
        "(?:[^\\s,;0-9-]|^[0-9]+\\.[0-9]+\\.?\\s.*[0-9])( )(?:[0-9]{1,4}|[ivxl]{1,6})$"));
    QList<QTextLayout::FormatRange> formats;
    const QString &text = display(index);
    QFont bold = font;
    bold.setWeight(QFont::DemiBold);
    const QFontMetricsF plainMetrics(font), boldMetrics(bold);
    const qreal edge = qMin(columnWidth(), 560 * m_zoom) - 1;
    for (qsizetype start = 0; start < text.size();) {
        qsizetype end = text.indexOf(QChar(QChar::LineSeparator), start);
        if (end < 0) end = text.size();
        const QString line = text.mid(start, end - start);
        const QRegularExpressionMatch number = leader.match(line);
        if (number.hasMatch()) {
            int letters = 0, upper = 0;
            for (const QChar c : line) {
                letters += c.isLetter() ? 1 : 0;
                upper += c.isUpper() ? 1 : 0;
            }
            const bool chapter = letters >= 4 && upper * 100 >= letters * 85;
            QTextLayout::FormatRange range;
            range.start = int(start);
            range.length = int(end - start);
            range.format.setFont(chapter ? bold : font);
            if (chapter) formats.append(range);
            const qreal gap = edge - (chapter ? boldMetrics : plainMetrics).horizontalAdvance(line);
            if (gap > 0) {
                range.start = int(start + number.capturedStart(1));
                range.length = 1;
                range.format.setFontLetterSpacingType(QFont::AbsoluteSpacing);
                range.format.setFontLetterSpacing(gap);
                formats.append(range);
            }
        }
        start = end + 1;
    }
    return formats;
}

QTextLayout *LiquidView::layout(int index) const
{
    auto it = m_layouts.constFind(index);
    if (it != m_layouts.cend()) return it.value();
    if (m_layouts.size() >= kMaxLayouts) {
        qDeleteAll(m_layouts);
        m_layouts.clear();
    }
    const QFont font = fontFor(m_blocks.at(index).kind);
    auto *layout = new QTextLayout(display(index), font);
    const QList<QTextLayout::FormatRange> formats = inlineFormats(index, font);
    const bool lines = m_blocks.at(index).kind == QLatin1String("listing");
    const QList<QTextLayout::FormatRange> columns = lines ? listingFormats(index, font) : QList<QTextLayout::FormatRange>();
    if (!formats.isEmpty() || !columns.isEmpty()) layout->setFormats(columns + formats);
    const QVector<Inline> formulas = formats.isEmpty() ? QVector<Inline>() : m_inlines.value(index);
    int next = 0; // formulas come in text order, as lines do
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
        // Room above and below for formulas taller than the line.
        qreal above = 0, below = 0;
        for (; next < formulas.size() && formulas.at(next).shown < line.textStart() + line.textLength(); ++next) {
            const Inline &item = formulas.at(next);
            above = qMax(above, item.baseline - line.ascent());
            below = qMax(below, item.size.height() - item.baseline - line.descent());
        }
        y += above;
        line.setPosition(QPointF(0, y));
        y += line.height() + below;
    }
    layout->endLayout();
    if (!formulas.isEmpty()) m_textHeights.insert(index, y);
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
        const auto withFormulas = m_inlines.contains(index) ? m_textHeights.constFind(index) : m_textHeights.cend();
        m_heights[index] = withFormulas != m_textHeights.cend() ? withFormulas.value()
                         : count > 0 ? l->lineAt(count - 1).y() + l->lineAt(count - 1).height()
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
            m_hold.character = toSource(index, line.textStart());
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
    const int held = toDisplay(index, m_hold.character);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (held < line.textStart() + line.textLength() || i == l->lineCount() - 1) {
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
        clearTypeset();
        if (m_mathSizes.size() > 20000) m_mathSizes.clear();
        for (const int index : std::as_const(m_typesetBlocks)) m_cropChars.remove(index);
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

