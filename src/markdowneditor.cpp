#include "markdowneditor.h"

#include "markdownrenderer.h"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>

#include "theme.h"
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

namespace {
constexpr int kUndoLimit = 200;
// Note text is 90% of the UI font; headings scale from it. One table for both
// rendered and raw (editing) headings, so a heading never changes size when
// the cursor enters it.
constexpr qreal kBodyScale = 0.9;
constexpr qreal kCodePadding = 8; // inside code bands
constexpr qreal kMaxCellWidth = 340; // table columns wrap beyond this
constexpr qreal kHeadingScale[] = {1.0, 1.6, 1.35, 1.18, 1.08, 1.0, 1.0};
// Line height as a percentage of the font's natural height, for every line
// (rendered and raw alike, so nothing moves when the cursor enters a line).
constexpr int kLineHeightPercent = 135;
constexpr int kHtmlCacheLimit = 1000;

QRegularExpression tableSeparatorPattern()
{
    return QRegularExpression(
        QStringLiteral("^\\s*\\|?\\s*:?-{3,}:?\\s*(\\|\\s*:?-{3,}:?\\s*)+\\|?\\s*$"));
}

bool isTableLine(const QString &line)
{
    const QString trimmed = line.trimmed();
    const int pipes = static_cast<int>(line.count(QLatin1Char('|')));
    return pipes > 0 && (trimmed.startsWith(QLatin1Char('|')) || pipes >= 2);
}

bool isListItem(const QString &line)
{
    static const QRegularExpression listPattern(QStringLiteral("^\\s*([-*+]|\\d+\\.)\\s"));
    return listPattern.match(line).hasMatch();
}

QString normalizeTableRow(const QString &line)
{
    QString row = line.trimmed();
    if (!row.startsWith(QLatin1Char('|'))) {
        row.prepend(QLatin1Char('|'));
    }
    if (!row.endsWith(QLatin1Char('|'))) {
        row.append(QLatin1Char('|'));
    }
    return row;
}
} // namespace

QVector<MarkdownEditor::LineDecor> MarkdownEditor::computeDecor(const QStringList &lines)
{
    static const QRegularExpression listItem(
        QStringLiteral("^([ \\t]*)([-*+]|(\\d{1,9})[.)])([ \\t]+)(\\[([ xX])\\][ \\t]+)?"));
    static const QRegularExpression quote(QStringLiteral("^( {0,3}>[ ]?)+"));
    static const QRegularExpression setextUnderline(QStringLiteral("^ {0,3}(=+|-+)[ \\t]*$"));
    static const QRegularExpression atxHeading(QStringLiteral("^ {0,3}(#{1,6})(?:[ \\t]|$)"));

    QVector<LineDecor> decor(lines.size());
    QVector<int> indents;   // open list levels (indent columns)
    QVector<int> counters;  // last ordered number per level
    bool inFence = false;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        LineDecor &d = decor[i];
        if (trimmed.startsWith(QLatin1String("```")) || trimmed.startsWith(QLatin1String("~~~"))) {
            inFence = !inFence;
            continue;
        }
        if (inFence) {
            continue;
        }
        if (trimmed.isEmpty()) {
            continue; // lists survive blank lines
        }
        if (const auto m = listItem.match(line); m.hasMatch()) {
            int indent = 0;
            for (const QChar c : m.captured(1)) indent += c == QLatin1Char('\t') ? 4 : 1;
            while (!indents.isEmpty() && indent < indents.last()) {
                indents.removeLast();
                counters.removeLast();
            }
            if (indents.isEmpty() || indent > indents.last()) {
                indents.append(indent);
                counters.append(0);
            }
            d.kind = LineDecor::List;
            d.level = quint8(qMin<qsizetype>(indents.size() - 1, 8));
            if (!m.captured(3).isEmpty()) {
                const int written = m.captured(3).toInt();
                // Display numbers like a renderer would: the first item sets
                // the start, later ones count up from it.
                d.number = counters.last() > 0 ? counters.last() + 1 : written;
                counters.last() = d.number;
            } else {
                counters.last() = 0;
            }
            if (!m.captured(5).isEmpty()) {
                d.task = m.captured(6) == QLatin1String(" ") ? 0 : 1;
            }
            d.stripChars = int(m.capturedEnd(0));
            continue;
        }
        if (const auto m = quote.match(line); m.hasMatch()) {
            d.kind = LineDecor::Quote;
            d.quoteDepth = quint8(qMin<qsizetype>(m.captured(0).count(QLatin1Char('>')), 8));
            d.stripChars = int(m.capturedEnd(0));
            indents.clear();
            counters.clear();
            continue;
        }
        const bool indentedCode = (line.startsWith(QLatin1String("    ")) || line.startsWith(QLatin1Char('\t')))
            && indents.isEmpty()
            && (i == 0 || lines.at(i - 1).trimmed().isEmpty() || decor.at(i - 1).kind == LineDecor::IndentedCode);
        if (indentedCode) {
            d.kind = LineDecor::IndentedCode;
            d.stripChars = line.startsWith(QLatin1Char('\t')) ? 1 : 4;
            continue;
        }
        if (const auto m = atxHeading.match(line); m.hasMatch()) {
            d.kind = LineDecor::Heading;
            d.level = quint8(m.capturedLength(1));
        } else if (i + 1 < lines.size() && !trimmed.startsWith(QLatin1Char('|'))) {
            // A paragraph line followed by ==== or ---- is a setext heading.
            if (const auto u = setextUnderline.match(lines.at(i + 1)); u.hasMatch()) {
                d.kind = LineDecor::Heading;
                d.level = u.captured(1).startsWith(QLatin1Char('=')) ? 1 : 2;
                decor[i + 1].kind = LineDecor::Heading; // underline belongs to it
                decor[i + 1].level = d.level;
                ++i;
            }
        }
        indents.clear();
        counters.clear();
    }
    return decor;
}

void MarkdownEditor::applySpacing(QTextBlockFormat &format, const LineDecor &decor, bool afterTable)
{
    if (decor.kind == LineDecor::List || decor.kind == LineDecor::Quote) {
        format.setTopMargin(0);
        format.setBottomMargin(0);
        format.setLeftMargin(leftMarginFor(decor));
    } else if (decor.kind == LineDecor::Heading) {
        // Breathing room above headings, scaled by level.
        static constexpr int kTop[] = {0, 18, 14, 10, 8, 6, 6};
        format.setTopMargin(kTop[qBound(0, int(decor.level), 6)]);
        format.setBottomMargin(4);
    } else {
        // Qt's HTML import gives <p> 12 px margins (only sometimes: the
        // first block keeps them); the raw line has none. Zero them so a
        // paragraph is the same height rendered and while editing.
        format.setTopMargin(0);
        format.setBottomMargin(0);
    }
    if (afterTable) {
        format.setTopMargin(qMax<qreal>(format.topMargin(), 12)); // gap below tables
    }
}

int MarkdownEditor::leftMarginFor(const LineDecor &decor)
{
    switch (decor.kind) {
    case LineDecor::List: return 40 + 24 * decor.level;
    case LineDecor::Quote: return 18 * decor.quoteDepth;
    case LineDecor::IndentedCode: return 0;
    default: return 0;
    }
}

QTextTable *MarkdownEditor::insertCodeTable(QTextCursor &cursor, int firstLine, int lastLine,
                                            bool fence, int *holderBlock,
                                            QVector<int> *lineBlocks)
{
    qreal content = 0;
    // The font the code is actually drawn in: the code format's family on
    // the document's size.
    const QFontMetricsF codeMetrics(m_codeFormat.font().resolve(document()->defaultFont()));
    for (int line = firstLine; line <= lastLine; ++line) {
        QString shown = m_lines.at(line);
        if (fence) {
            const QString trimmed = shown.trimmed();
            if (trimmed.startsWith(QStringLiteral("```")) || trimmed.startsWith(QStringLiteral("~~~"))) {
                shown = trimmed.mid(3).trimmed();
            }
        } else {
            shown = shown.mid(m_decor.at(line).stripChars);
        }
        content = qMax(content, codeMetrics.horizontalAdvance(shown) + 2 * kCodePadding + 8);
    }
    const qreal width = qMax(visibleColumn(), content);

    *holderBlock = cursor.blockNumber();
    QTextTableFormat format;
    format.setWidth(QTextLength(QTextLength::FixedLength, width));
    // Inner padding keeps code off the band's edges; the margins separate
    // the band from the prose around it. Same in rendered and raw modes, so
    // entering the block never changes its height.
    format.setCellPadding(kCodePadding);
    format.setCellSpacing(0);
    format.setBorder(0);
    format.setBackground(m_codeBackground);
    format.setTopMargin(4);
    format.setBottomMargin(10);
    format.setLeftMargin(-m_columnInset);
    QTextTable *table = cursor.insertTable(1, 1, format);
    m_codeTables.insert(table);

    QTextCursor inside(table->cellAt(0, 0).firstCursorPosition());
    inside.setCharFormat(QTextCharFormat());
    const QTextBlockFormat defaultBlockFormat;
    for (int line = firstLine; line <= lastLine; ++line) {
        if (line != firstLine) inside.insertBlock(defaultBlockFormat);
        const bool rawLine = m_rawFirstLine >= 0 && line >= m_rawFirstLine
            && line <= m_rawLastLine;
        QTextBlockFormat blockFormat = inside.blockFormat();
        blockFormat.setTopMargin(0);
        blockFormat.setBottomMargin(0);
        blockFormat.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
        blockFormat.setNonBreakableLines(true); // code never wraps; it scrolls
        if (rawLine) {
            blockFormat.setBackground(m_rawBackground);
        } else {
            blockFormat.clearBackground();
        }
        inside.setBlockFormat(blockFormat);

        const QString text = m_lines.at(line);
        const QString trimmed = text.trimmed();
        const bool marker = fence
            && (trimmed.startsWith(QStringLiteral("```")) || trimmed.startsWith(QStringLiteral("~~~")));
        if (marker) {
            QTextCharFormat dim = m_codeFormat;
            dim.setForeground(m_markupFormat.foreground());
            inside.insertText(rawLine ? text : trimmed.mid(3).trimmed(), dim);
            if (inside.block().text().isEmpty()) {
                inside.setBlockCharFormat(m_codeFormat);
            }
        } else {
            inside.insertText(fence ? text : text.mid(m_decor.at(line).stripChars), m_codeFormat);
        }
        lineBlocks->append(inside.blockNumber());
        m_renderedBlockFormats.insert(line, inside.blockFormat());
    }

    // The band is the cell's background, so it covers the inner padding
    // too (block backgrounds would stop at the text). Set last: the cell's
    // format lives in its first block's char format, which the fence line's
    // setBlockCharFormat above replaces (that hid every fenced band).
    {
        QTextTableCell cell = table->cellAt(0, 0);
        QTextTableCellFormat cellFormat = cell.format().toTableCellFormat();
        cellFormat.setBackground(m_codeBackground);
        cell.setFormat(cellFormat);
    }

    // Leave the outer cursor on the empty block after the table, so the next
    // construct continues there instead of inside the code cell.
    cursor = QTextCursor(document());
    cursor.setPosition(table->lastPosition() + 1);
    ScrollBlock block{table, firstLine, lastLine, width, true};
    block.content = content;
    m_scrollBlocks.append(block);
    return table;
}

void MarkdownEditor::makeTableScrollable(QTextTable *table, int firstLine, int lastLine,
                                         bool code, qreal width)
{
    if (!table) return;
    QVector<qreal> natural; // tables: capped natural width per column
    if (!code) {
        const int columns = table->columns();
        QVector<qreal> columnWidth(columns, 0);
        for (int row = 0; row < table->rows(); ++row) {
            for (int column = 0; column < columns; ++column) {
                const QTextTableCell cell = table->cellAt(row, column);
                QTextBlock block = cell.firstCursorPosition().block();
                while (block.isValid() && block.position() <= cell.lastPosition()) {
                    qreal lineWidth = 0;
                    for (auto it = block.begin(); !it.atEnd(); ++it) {
                        const QTextFragment fragment = it.fragment();
                        QFont f = fragment.charFormat().font();
                        if (f.family().isEmpty()) f = document()->defaultFont();
                        lineWidth += QFontMetricsF(f).horizontalAdvance(fragment.text());
                    }
                    // Sentence-length cells wrap inside a capped column
                    // instead of stretching the table across the screen.
                    columnWidth[column] = qMax(columnWidth[column],
                                               qMin(lineWidth + 24, kMaxCellWidth));
                    block = block.next();
                }
            }
        }
        natural = columnWidth;
        // Quiet grid: collapsed hairlines and a raised, left-aligned header
        // row (Qt's HTML tables default to thick bevelled double lines and
        // centred headers). Column widths are set by fitTableColumns().
        QTextTableFormat format = table->format();
        format.setBorderCollapse(true);
        format.setBorder(0);
        format.setCellSpacing(0);
        format.setCellPadding(7);
        table->setFormat(format);
        // Rows are separated by hairlines; the header sits on a raised band
        // with a stronger rule under it.
        for (int row = 0; row < table->rows(); ++row) {
            for (int column = 0; column < columns; ++column) {
                QTextTableCell cell = table->cellAt(row, column);
                QTextTableCellFormat cellFormat = cell.format().toTableCellFormat();
                cellFormat.setTopBorder(0);
                cellFormat.setLeftBorder(0);
                cellFormat.setRightBorder(0);
                cellFormat.setBottomBorder(1);
                cellFormat.setBottomBorderStyle(QTextFrameFormat::BorderStyle_Solid);
                cellFormat.setBottomBorderBrush(row == 0 ? Theme::BorderHi : Theme::Border);
                if (row == 0) cellFormat.setBackground(Theme::Raised);
                cell.setFormat(cellFormat);
                if (row != 0) continue;
                for (QTextBlock b = cell.firstCursorPosition().block();
                     b.isValid() && b.position() <= cell.lastPosition(); b = b.next()) {
                    QTextCursor c(b);
                    QTextBlockFormat bf = c.blockFormat();
                    bf.setAlignment(Qt::AlignLeft);
                    c.setBlockFormat(bf);
                }
            }
        }
    }
    ScrollBlock block{table, firstLine, lastLine, width, code, natural};
    fitTableColumns(block); // tables only; code blocks have no columns
    m_scrollBlocks.append(block);
}

void MarkdownEditor::fitTableColumns(ScrollBlock &block) const
{
    // Natural (capped) column widths: long cells wrap at the cap, and a
    // table wider than the space right of the text scrolls sideways. A
    // narrow table still spans the text column.
    if (!block.table) return;
    const qreal column = visibleColumn();
    if (block.code) {
        // The band spans the shown column; only longer lines scroll.
        block.width = qMax(column, block.content);
        return;
    }
    if (block.natural.isEmpty()) return;
    QVector<qreal> widths = block.natural;
    qreal sum = 0;
    for (qreal w : std::as_const(widths)) sum += w;
    if (sum < column) {
        widths.last() += column - sum;
        sum = column;
    }
    QVector<QTextLength> constraints;
    constraints.reserve(widths.size());
    for (qreal w : std::as_const(widths)) constraints.append(QTextLength(QTextLength::FixedLength, w));
    QTextTableFormat format = block.table->format();
    if (format.columnWidthConstraints() == constraints && qFuzzyCompare(block.width, sum)) return;
    format.setColumnWidthConstraints(constraints);
    format.setWidth(QTextLength(QTextLength::FixedLength, sum));
    block.width = sum;
    block.table->setFormat(format);
}

MarkdownEditor::MarkdownEditor(QWidget *parent)
    : QTextEdit(parent)
{
    setAcceptDrops(false);
    setTabChangesFocus(false);
    setCursorWidth(0); // draw our own caret in paintEvent()
    // Notes read in the shared interface face (Inter), not the desktop
    // default, which may be monospace; code is JetBrains Mono.
    QFont noteFont(Theme::NoteFamily);
    noteFont.setFamilies(Theme::noteFamilies());
    noteFont.setPointSizeF(Theme::NotePointSize);
    // Skip OpenType shaping (kerning/ligatures) for Latin text: re-wrapping a
    // long note on resize is ~4x faster (22 -> 5.5 ms in perf-bench), and the
    // difference is invisible at body size. Complex scripts still shape.
    noteFont.setStyleStrategy(QFont::PreferNoShaping);
    setFont(noteFont);
    // Prose wraps to a fixed-width reading column; code and tables scroll
    // inside their own block, so the editor itself never scrolls sideways.
    setLineWrapMode(QTextEdit::WidgetWidth);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // A table or code band wider than the pane makes the document wider
    // than the viewport; that width is scrolled inside the block, never by
    // the editor (a trackpad swipe or the caret would otherwise shift
    // everything sideways).
    connect(horizontalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int max) {
        if (max != 0) horizontalScrollBar()->setRange(0, 0);
    });
    document()->setDocumentMargin(24);
    measureColumn();

    m_hiddenFormat = QTextCharFormat();
    m_hiddenFormat.setForeground(QColor(Qt::transparent));
    m_hiddenFormat.setFontPointSize(1);

    m_codeBackground = palette().color(QPalette::AlternateBase);
    m_codeFormat.setFontFamilies({Theme::CodeFamily});
    // Code sits a little smaller than the Inter body.
    m_codeFormat.setFontPointSize(Theme::NotePointSize * 0.88);
    m_codeFormat.setForeground(Theme::Code);

    m_markupFormat = QTextCharFormat();
    const QColor markupColor = Theme::TextMuted;
    m_markupFormat.setForeground(markupColor);

    QColor rawBackground = palette().color(QPalette::Highlight);
    rawBackground.setAlpha(28);
    m_rawBackground = rawBackground;

    connect(document(), &QTextDocument::contentsChange, this,
            [this](int position, int charsRemoved, int charsAdded) {
                if (!m_rebuilding) {
                    applyDocumentChange(position, charsRemoved, charsAdded);
                }
            });
    connect(this, &QTextEdit::cursorPositionChanged, this, &MarkdownEditor::onCursorMoved);
    connect(this, &QTextEdit::cursorPositionChanged, this, &MarkdownEditor::followCaretInBlock);
    connect(this, &QTextEdit::cursorPositionChanged, this, &MarkdownEditor::formatStateChanged);
}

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

QPair<int, int> MarkdownEditor::findStep(const QString &query, int direction)
{
    if (query.isEmpty()) {
        clearFind();
        return {-1, 0};
    }
    QTextDocument *doc = document();
    auto visible = [](const QTextCursor &match) {
        // Markup hidden in rendered mode is transparent: not a match.
        QTextCursor probe(match.document());
        probe.setPosition(match.selectionStart() + 1);
        return probe.charFormat().foreground().color().alpha() != 0;
    };
    auto findFrom = [&](int position, bool backward) {
        QTextDocument::FindFlags flags;
        if (backward) flags |= QTextDocument::FindBackward;
        QTextCursor from(doc);
        from.setPosition(position);
        for (int guard = 0; guard < 10000; ++guard) {
            const QTextCursor hit = doc->find(query, from, flags);
            if (hit.isNull() || visible(hit)) return hit;
            from.setPosition(backward ? hit.selectionStart() : hit.selectionEnd());
        }
        return QTextCursor();
    };
    const QTextCursor current = textCursor();
    const bool backward = direction < 0;
    int start = direction == 0 ? current.selectionStart()
              : backward ? current.selectionStart() : current.selectionEnd();
    QTextCursor hit = findFrom(start, backward);
    if (hit.isNull()) hit = findFrom(backward ? doc->characterCount() - 1 : 0, backward); // wrap
    if (hit.isNull()) {
        clearFind();
        return {-1, 0};
    }
    // The match's text: entering its paragraph may re-render it raw (the
    // markup appears), so find it again by text after the caret moves.
    const int at = hit.selectionStart();
    setTextCursor(hit);
    QTextCursor selected = textCursor();
    if (selected.selectedText().compare(query, Qt::CaseInsensitive) != 0) {
        QTextCursor again = findFrom(qMax(0, qMin(at, selected.position()) - query.size() - 8), false);
        if (!again.isNull()) setTextCursor(again);
    }
    ensureCursorVisible();
    // Every match, highlighted; the current one is the selection itself.
    QList<QTextEdit::ExtraSelection> extras;
    QTextCharFormat format;
    QColor fill = Theme::Warning; // amber; the current match is the selection
    fill.setAlpha(60);
    format.setBackground(fill);
    int index = -1;
    const int selectedStart = textCursor().selectionStart();
    QTextCursor scan(doc);
    for (int guard = 0; guard < 5000; ++guard) {
        scan = doc->find(query, scan);
        if (scan.isNull()) break;
        if (!visible(scan)) continue;
        if (scan.selectionStart() == selectedStart) index = int(extras.size());
        extras.append({scan, format});
    }
    setExtraSelections(extras);
    return {index, int(extras.size())};
}

void MarkdownEditor::clearFind()
{
    if (!extraSelections().isEmpty()) setExtraSelections({});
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

bool MarkdownEditor::stripInternalChars(QString &text)
{
    const QString original = text;
    // U+2028 (line separator, from rich-text pastes) is a real line break:
    // keep it as a Markdown hard break instead of deleting it.
    text.replace(QChar(0x2028), QStringLiteral("  \n"));
    text.removeIf([](QChar c) {
        const ushort u = c.unicode();
        return u == 0xFDD0 || u == 0xFDD1 || u == 0xFFFC;
    });
    return text != original;
}

QString MarkdownEditor::htmlToMarkdown(const QString &html)
{
    // Pastes from terminals and editors style everything with a monospace
    // font; Qt's Markdown writer would turn that into code spans. Drop font
    // families first (real code keeps its <pre>/<code> tags).
    QString cleaned = html;
    static const QRegularExpression fontFamily(QStringLiteral("font-family\\s*:[^;\"]*;?"),
                                               QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression fontFace(QStringLiteral("\\sface=\"[^\"]*\""),
                                             QRegularExpression::CaseInsensitiveOption);
    cleaned.remove(fontFamily);
    cleaned.remove(fontFace);
    QTextDocument doc;
    doc.setHtml(cleaned);
    QString markdown = doc.toMarkdown(QTextDocument::MarkdownDialectGitHub);
    stripInternalChars(markdown);
    return markdown.trimmed();
}

void MarkdownEditor::insertFromMimeData(const QMimeData *source)
{
    if (!source) {
        return;
    }
    QString markdown = source->hasHtml() ? htmlToMarkdown(source->html()) : source->text();
    if (markdown.isEmpty()) {
        markdown = source->text();
    }
    markdown.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    stripInternalChars(markdown);
    if (markdown.isEmpty()) {
        return;
    }
    QTextCursor cursor = textCursor();
    if (cursor.hasSelection() && ensureSelectionRaw(cursor)) {
        cursor.removeSelectedText(); // goes through the normal edit path
        setTextCursor(cursor);
        cursor = textCursor();
    }
    // Multi-line pastes (tables, headings, lists) are blocks: give them
    // their own lines instead of gluing them onto the current one.
    if (markdown.contains(QLatin1Char('\n'))) {
        if (cursor.positionInBlock() > 0) {
            markdown.prepend(QStringLiteral("\n\n"));
        }
        if (!cursor.atBlockEnd()) {
            markdown.append(QStringLiteral("\n\n"));
        }
    }
    insertMarkdownAtCursor(markdown);
}

void MarkdownEditor::setMarkdownSource(const QString &markdown)
{
    QString normalized = markdown;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    stripInternalChars(normalized);

    m_source = normalized;
    m_rawFirstLine = 0;
    m_rawLastLine = 0;
    m_sourceAtRegionStart = m_source;
    m_undoStack.clear();
    // Sideways scroll positions belong to the note being shown; a new note's
    // tables and code start unscrolled.
    m_hscroll.clear();

    rebuild();
    placeCursor(0, 0);
    verticalScrollBar()->setValue(0);
    document()->setModified(false);
}

QString MarkdownEditor::markdownSource() const
{
    return m_source;
}

void MarkdownEditor::setPlaceholderText(const QString &text)
{
    m_placeholder = text;
    QTextEdit::setPlaceholderText(QString()); // drawn at the caret in paintEvent
    viewport()->update();
}

QString MarkdownEditor::sentenceAtCursor() const
{
    const QTextCursor cursor = textCursor();
    int line = lineForBlock(cursor.block().blockNumber());
    if (line < 0 && cursorInRawRegion()) {
        line = m_rawFirstLine;
    }
    const QStringList lines = m_source.split(QLatin1Char('\n'));

    // Table rows, fences and indented code are not sentences: skip them and
    // fall back to the nearest prose line instead of seeding Markov garbage.
    auto isProse = [](QString text) {
        text = text.trimmed();
        if (text.isEmpty() || text.startsWith(QLatin1Char('|'))
            || text.startsWith(QLatin1String("```")) || text.startsWith(QLatin1String("~~~"))
            || text.startsWith(QLatin1Char('\t')) || text.startsWith(QLatin1String("    "))) {
            return false;
        }
        int letters = 0;
        for (const QChar c : text) {
            if (c.isLetter()) ++letters;
        }
        return letters >= 3;
    };
    int originalLine = line;
    if (originalLine < 0) {
        // A table cell or another construct without a direct line mapping:
        // use the nearest preceding mapped block as the fallback anchor.
        for (QTextBlock block = cursor.block().previous(); block.isValid();
             block = block.previous()) {
            const int mapped = lineForBlock(block.blockNumber());
            if (mapped >= 0) {
                originalLine = mapped;
                break;
            }
        }
    }
    if (line >= 0 && line < lines.size() && !isProse(lines.at(line))) {
        line = -1;
    }

    auto clean = [](QString text) {
        text.replace(QRegularExpression(QStringLiteral("^\\s*(#{1,6}|>|[-*+]|\\d+[.)])\\s*")),
                     QString());
        // Markdown links (including the app's anchor links) contribute only
        // their visible label to the query.
        text.replace(QRegularExpression(QStringLiteral("\\[([^\\]]*)\\]\\([^)]*\\)")),
                     QStringLiteral("\\1"));
        text.remove(QRegularExpression(QStringLiteral("[*_`]{1,3}")));
        text.replace(QStringLiteral("\\["), QStringLiteral("["));
        text.replace(QStringLiteral("\\]"), QStringLiteral("]"));
        text = text.simplified();
        if (text.size() > 320) {
            text.truncate(320);
        }
        return text;
    };

    if (line >= 0 && line < lines.size()) {
        const QString text = lines.at(line);
        const int blockLength = qMax(1, cursor.block().length() - 1);
        const int column = cursorInRawRegion()
            ? cursor.positionInBlock()
            : qBound(0, int(qreal(cursor.positionInBlock()) * text.size() / blockLength),
                     int(text.size()));
        int start = 0;
        for (int i = qMin(column, int(text.size())) - 1; i >= 0; --i) {
            const QChar c = text.at(i);
            if ((c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?'))
                && (i + 1 >= text.size() || text.at(i + 1).isSpace())) {
                start = i + 1;
                break;
            }
        }
        while (start < text.size() && text.at(start).isSpace()) {
            ++start;
        }
        int end = text.size();
        for (int i = qMax(column, start); i < text.size(); ++i) {
            const QChar c = text.at(i);
            if ((c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?'))
                && (i + 1 >= text.size() || text.at(i + 1).isSpace())) {
                end = i + 1;
                break;
            }
        }
        const QString sentence = clean(text.mid(start, end - start));
        if (!sentence.isEmpty()) {
            return sentence;
        }
    }

    // Blank line (or an unmapped block): use the nearest non-empty previous
    // line so Ctrl+K still has something meaningful to search for.
    for (int i = originalLine - 1; i >= 0 && i >= originalLine - 4; --i) {
        if (i < lines.size() && isProse(lines.at(i))) {
            const QString fallback = clean(lines.at(i));
            if (!fallback.isEmpty()) {
                return fallback;
            }
        }
    }
    return {};
}

void MarkdownEditor::insertMarkdownAtCursor(const QString &markdown)
{
    if (markdown.isEmpty()) {
        return;
    }
    QTextCursor cursor = textCursor();
    int line = lineForBlock(cursor.block().blockNumber());
    if (line < 0 && cursorInRawRegion()) {
        line = m_rawFirstLine;
    }
    QStringList lines = m_source.split(QLatin1Char('\n'));
    if (line < 0 || line >= lines.size()) {
        return;
    }
    const int blockLength = qMax(1, cursor.block().length() - 1);
    const int column = cursorInRawRegion()
        ? cursor.positionInBlock()
        : qBound(0, int(qreal(cursor.positionInBlock()) * lines.at(line).size() / blockLength),
                 int(lines.at(line).size()));

    pushUndoSnapshot();
    lines[line].insert(column, markdown);
    m_source = lines.join(QLatin1Char('\n'));
    m_sourceAtRegionStart = m_source;
    m_rawFirstLine = -1;
    m_rawLastLine = -1;
    openRegionForLine(line, column + int(markdown.size()));
    emit sourceEdited(-1, 0, 0);
    emit sourceChanged();
}

QString MarkdownEditor::currentLineSource() const
{
    const QTextCursor cursor = textCursor();
    const int position = cursor.hasSelection() ? cursor.selectionStart() : cursor.position();
    int line = lineForBlock(document()->findBlock(position).blockNumber());
    if (line < 0 && m_rawFirstLine >= 0
        && position >= m_rawDocStart && position <= m_rawDocEnd) {
        line = m_rawFirstLine;
    }
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    return (line >= 0 && line < lines.size()) ? lines.at(line) : QString();
}

QVector<MarkdownEditor::Construct> MarkdownEditor::parseConstructs(const QStringList &lines) const
{
    QVector<Construct> constructs;
    const QRegularExpression separator = tableSeparatorPattern();
    const int count = lines.size();

    int i = 0;
    while (i < count) {
        const QString trimmed = lines.at(i).trimmed();

        if (trimmed.startsWith(QStringLiteral("```")) || trimmed.startsWith(QStringLiteral("~~~"))) {
            const QChar fenceChar = trimmed.at(0);
            int j = i + 1;
            while (j < count && !lines.at(j).trimmed().startsWith(QString(3, fenceChar))) {
                ++j;
            }
            if (j < count) {
                ++j;
            }
            constructs.append({i, j - 1, Construct::Fence});
            i = j;
            continue;
        }

        if (isTableLine(lines.at(i))) {
            int j = i;
            while (j + 1 < count && isTableLine(lines.at(j + 1))) {
                ++j;
            }
            bool hasSeparator = false;
            for (int k = i; k <= j; ++k) {
                if (separator.match(lines.at(k)).hasMatch()) {
                    hasSeparator = true;
                    break;
                }
            }
            if (hasSeparator) {
                constructs.append({i, j, Construct::Table});
                i = j + 1;
                continue;
            }
        }

        // Setext heading: the text line and its ===/--- underline render as one.
        static const QRegularExpression setextUnderline(QStringLiteral("^ {0,3}(=+|-+)[ \\t]*$"));
        if (i + 1 < count && !trimmed.isEmpty() && !isListItem(lines.at(i))
            && !trimmed.startsWith(QLatin1Char('#')) && !trimmed.startsWith(QLatin1Char('>'))
            && setextUnderline.match(lines.at(i + 1)).hasMatch()) {
            constructs.append({i, i + 1, Construct::Single});
            i += 2;
            continue;
        }

        constructs.append({i, i, Construct::Single});
        ++i;
    }

    return constructs;
}

void MarkdownEditor::formatRawLine(QTextCursor &cursor, const QString &line)
{
    cursor.insertText(line);
    const int start = cursor.position() - static_cast<int>(line.length());

    struct Span { int start; int length; QTextCharFormat format; };
    QVector<Span> spans;

    auto mark = [&spans](int pos, int length, const QTextCharFormat &format) {
        if (length > 0) {
            spans.append({pos, length, format});
        }
    };

    // First dim every markup character; styled content spans are added after
    // so they win where they overlap.
    const QRegularExpression markers(QStringLiteral("(#{1,6}|\\*\\*|__|\\*|_|~~|`|\\[|\\]|\\(|\\)|\\|)"));
    auto markerIt = markers.globalMatch(line);
    while (markerIt.hasNext()) {
        const QRegularExpressionMatch match = markerIt.next();
        mark(static_cast<int>(match.capturedStart(1)),
             static_cast<int>(match.capturedLength(1)),
             m_markupFormat);
    }

    const QRegularExpression heading(QStringLiteral("^(#{1,6})(\\s+)"));
    const auto headingMatch = heading.match(line);
    int headingLevel = 0;
    int headingStart = 0;
    if (headingMatch.hasMatch()) {
        headingLevel = static_cast<int>(headingMatch.capturedLength(1));
        headingStart = static_cast<int>(headingMatch.capturedEnd(0));
        // The marker lives in the left gutter while editing; keep the
        // heading text at exactly the rendered position.
        mark(0, headingStart, m_hiddenFormat);
    }

    // List markers and quote prefixes live in the gutter while editing (like
    // heading #s), so raw text sits exactly where the rendered text was.
    // Hide indentation + marker; the length is end - 0 (it used to pass the
    // end position as a length, which also hid the first letters of nested items).
    static const QRegularExpression listMarker(
        QStringLiteral("^([ \\t]*)([-*+]|\\d{1,9}[.)])([ \\t]+)(\\[[ xX]\\][ \\t]+)?"));
    const auto listMatch = listMarker.match(line);
    if (listMatch.hasMatch()) {
        mark(0, static_cast<int>(listMatch.capturedEnd(0)), m_hiddenFormat);
    } else {
        static const QRegularExpression quotePrefix(QStringLiteral("^( {0,3}>[ ]?)+"));
        if (const auto quoteMatch = quotePrefix.match(line); quoteMatch.hasMatch()) {
            mark(0, static_cast<int>(quoteMatch.capturedEnd(0)), m_hiddenFormat);
        }
    }

    auto styleDelimited = [&spans, &line, &mark](const QRegularExpression &pattern,
                                                  int contentGroup,
                                                  const QTextCharFormat &format) {
        auto it = pattern.globalMatch(line);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            mark(static_cast<int>(match.capturedStart(contentGroup)),
                 static_cast<int>(match.capturedLength(contentGroup)),
                 format);
        }
    };

    QTextCharFormat boldFormat;
    boldFormat.setFontWeight(QFont::Bold);
    styleDelimited(QRegularExpression(QStringLiteral("(\\*\\*|__)(?=\\S)(.+?)(?<=\\S)\\1")),
                   2, boldFormat);

    QTextCharFormat italicFormat;
    italicFormat.setFontItalic(true);
    styleDelimited(QRegularExpression(
                       QStringLiteral("(?<![*_])([*_])(?=\\S)(.+?)(?<=\\S)\\1(?![*_])")),
                   2, italicFormat);

    QTextCharFormat strikeFormat;
    strikeFormat.setFontStrikeOut(true);
    styleDelimited(QRegularExpression(QStringLiteral("~~(?=\\S)(.+?)(?<=\\S)~~")),
                   1, strikeFormat);

    QTextCharFormat codeFormat = m_codeFormat;
    codeFormat.setBackground(m_codeBackground);
    styleDelimited(QRegularExpression(QStringLiteral("`([^`\\n]+)`")), 1, codeFormat);

    QTextCharFormat linkFormat;
    linkFormat.setForeground(palette().color(QPalette::Link));
    linkFormat.setFontUnderline(true);
    styleDelimited(QRegularExpression(QStringLiteral("\\[((?:\\\\.|[^\\]\\\\])*)\\]\\([^)]*\\)")),
                   1, linkFormat);

    if (headingLevel > 0) {
        QTextCharFormat format; // regular weight: headings read by size
        const qreal baseSize = document()->defaultFont().pointSizeF();
        if (baseSize > 0) {
            format.setFontPointSize(baseSize * kHeadingScale[qBound(0, headingLevel, 6)]);
        }
        mark(headingStart, static_cast<int>(line.length()) - headingStart, format);
    }

    const int documentEnd = qMax(0, document()->characterCount() - 1);
    for (const Span &span : spans) {
        const int from = qMin(start + span.start, documentEnd);
        const int to = qMin(start + span.start + span.length, documentEnd);
        if (from >= to) {
            continue;
        }
        QTextCursor spanCursor(document());
        spanCursor.setPosition(from);
        spanCursor.setPosition(to, QTextCursor::KeepAnchor);
        spanCursor.mergeCharFormat(span.format);
    }
}
QVector<MarkdownEditor::Construct> MarkdownEditor::layoutConstructs(
    const QStringList &lines, const QVector<LineDecor> &decor) const
{
    // Consecutive indented-code lines are one code block for layout: one
    // scrollable band, one natural width. Other callers keep per-line
    // constructs so raw editing stays line-granular.
    QVector<Construct> constructs;
    for (const Construct &construct : parseConstructs(lines)) {
        if (construct.kind == Construct::Single
            && decor.at(construct.first).kind == LineDecor::IndentedCode) {
            if (!constructs.isEmpty() && constructs.last().kind == Construct::Code
                && constructs.last().last + 1 == construct.first) {
                constructs.last().last = construct.last;
            } else {
                constructs.append({construct.first, construct.last, Construct::Code});
            }
        } else {
            constructs.append(construct);
        }
    }
    return constructs;
}

MarkdownEditor::RenderedRange MarkdownEditor::renderConstructs(
    QTextCursor &cursor, const QVector<Construct> &constructs, int from, int to, bool first,
    bool &afterTable, bool &tableGapPending, int tail)
{
    // Renders constructs[from..to] at the cursor, exactly as a full rebuild
    // would at that point. `tail` blocks after the cursor's block belong to
    // later constructs and are left alone. Block numbers in the result are
    // absolute; blockToLine starts at `base`.
    RenderedRange out;
    const QStringList &lines = m_lines; // set by the caller for this render
    const QTextBlockFormat defaultBlockFormat;
    for (int ci = from; ci <= to; ++ci) {
        const Construct &construct = constructs.at(ci);
        const bool raw = m_rawFirstLine >= 0
            && construct.first <= m_rawLastLine
            && construct.last >= m_rawFirstLine;

        if (first) {
            first = false;
        } else if (!afterTable) {
            cursor.insertBlock(defaultBlockFormat);
        }

        cursor.setCharFormat(QTextCharFormat()); // nothing inherited from the previous block
        const int firstBlock = cursor.block().blockNumber();
        if (out.base < 0) out.base = firstBlock;
        out.constructStart.append(firstBlock);
        const bool constructHasText = !lines.at(construct.first).trimmed().isEmpty();
        const bool gapHere = tableGapPending && constructHasText;

        int codeHolder = -1;
        QVector<int> codeBlocks;
        QTextTable *table = nullptr;

        // Code fences and indented code live in a one-cell table: it gives
        // the block a natural width and its own horizontal offset without
        // moving any other block. Font and line height are identical in
        // rendered and raw modes, so entering the block never changes height.
        if (construct.kind == Construct::Fence || construct.kind == Construct::Code) {
            QTextBlockFormat holder = cursor.blockFormat();
            holder.setTopMargin(gapHere ? 12 : 0);
            holder.setBottomMargin(0);
            cursor.setBlockFormat(holder);
            insertCodeTable(cursor, construct.first, construct.last,
                            construct.kind == Construct::Fence, &codeHolder, &codeBlocks);
        } else if (raw) {
            for (int line = construct.first; line <= construct.last; ++line) {
                if (line != construct.first) {
                    cursor.insertBlock(defaultBlockFormat);
                }
                QTextBlockFormat format = m_renderedBlockFormats.value(line);
                if (m_decor.at(line).kind == LineDecor::IndentedCode) {
                    // Same font and spacing as rendered; the indentation is
                    // hidden like list markers so the text stays put.
                    const QString &text = lines.at(line);
                    int indent = 0;
                    while (indent < text.size() && indent < 4 && text.at(indent).isSpace()) ++indent;
                    cursor.insertText(text.left(indent), m_hiddenFormat);
                    cursor.insertText(text.mid(indent), m_codeFormat);
                    format.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
                } else {
                    formatRawLine(cursor, lines.at(line));
                }
                format.setBackground(m_rawBackground);
                applySpacing(format, m_decor.at(line), gapHere && line == construct.first);
                cursor.setBlockFormat(format);
            }
        } else {
            QString markdown =
                lines.mid(construct.first, construct.last - construct.first + 1).join(QLatin1Char('\n'));
            if (construct.kind == Construct::Table) {
                QStringList tableLines = markdown.split(QLatin1Char('\n'));
                for (QString &tableLine : tableLines) {
                    tableLine = normalizeTableRow(tableLine);
                }
                markdown = tableLines.join(QLatin1Char('\n'));
            } else if (construct.kind == Construct::Single && construct.first == construct.last
                       && (m_decor.at(construct.first).kind == LineDecor::List
                           || m_decor.at(construct.first).kind == LineDecor::Quote)) {
                // Render only the item / quoted text; bullets, numbers,
                // checkboxes and quote bars are painted in paintEvent().
                // (Qt's <ul>/<blockquote> import adds blocks and margins that
                // would shift the layout when the line becomes raw.)
                markdown = lines.at(construct.first).mid(m_decor.at(construct.first).stripChars);
            }

            if (construct.kind == Construct::Single && construct.first == construct.last
                && m_decor.at(construct.first).kind == LineDecor::IndentedCode) {
                QTextBlockFormat format = cursor.blockFormat();
                format.setBackground(m_codeBackground);
                format.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
                cursor.setBlockFormat(format);
                cursor.insertText(lines.at(construct.first).mid(m_decor.at(construct.first).stripChars),
                                  m_codeFormat);
                goto mapped;
            }

            if (m_fragmentFont != document()->defaultFont()) {
                m_fragmentCache.clear();
                m_fragmentFont = document()->defaultFont();
            }
            auto cached = m_fragmentCache.constFind(markdown);
            if (cached == m_fragmentCache.constEnd()) {
                if (m_fragmentCache.size() >= kHtmlCacheLimit) {
                    m_fragmentCache.clear();
                }
                // What insertHtml() does, minus re-parsing next time.
                cached = m_fragmentCache.insert(
                    markdown, QTextDocumentFragment::fromHtml(MarkdownRenderer::toQtHtml(markdown),
                                                             document()));
            }
            cursor.insertFragment(cached.value());
            if (construct.kind == Construct::Table) {
                // Qt registers a pasted table's frame only when the edit
                // block closes; close it here so currentTable() finds it.
                cursor.endEditBlock();
                cursor.beginEditBlock();
            }

            for (int b = firstBlock; b < document()->blockCount() - tail; ++b) {
                QTextCursor blockCursor(document()->findBlockByNumber(b));
                if (!table) table = blockCursor.currentTable();
                QTextBlockFormat format = blockCursor.blockFormat();
                if (b == firstBlock || construct.kind != Construct::Table) {
                    applySpacing(format, m_decor.at(construct.first), gapHere && b == firstBlock);
                    blockCursor.setBlockFormat(format);
                }
                if (m_decor.at(construct.first).kind == LineDecor::Heading) {
                    // Override Qt's <hN> size: it sets a size adjustment
                    // that wins over any point size (also on the line-end
                    // marker), so the rendered heading came out 25% larger
                    // than the raw one. Clear it fragment by fragment and
                    // set the shared scale: same size rendered and raw.
                    const qreal headingSize = document()->defaultFont().pointSizeF()
                        * kHeadingScale[qBound(0, int(m_decor.at(construct.first).level), 6)];
                    const QTextBlock headingBlock = blockCursor.block();
                    // Collect first: setCharFormat may merge fragments.
                    QVector<QTextFragment> fragments;
                    for (auto it = headingBlock.begin(); !it.atEnd(); ++it) {
                        fragments.append(it.fragment());
                    }
                    for (const QTextFragment &fragment : std::as_const(fragments)) {
                        QTextCharFormat format = fragment.charFormat();
                        format.clearProperty(QTextFormat::FontSizeAdjustment);
                        format.setFontPointSize(headingSize);
                        QTextCursor fragmentCursor(document());
                        fragmentCursor.setPosition(fragment.position());
                        fragmentCursor.setPosition(fragment.position() + fragment.length(),
                                                   QTextCursor::KeepAnchor);
                        fragmentCursor.setCharFormat(format);
                    }
                    QTextCharFormat blockChars = headingBlock.charFormat();
                    blockChars.clearProperty(QTextFormat::FontSizeAdjustment);
                    blockCursor.setBlockCharFormat(blockChars);
                }
            }
            if (construct.kind == Construct::Table && table) {
                makeTableScrollable(table, construct.first, construct.last, false, 0);
            }
        }
        mapped:

        const int lastBlock = document()->blockCount() - tail - 1;
        out.blockToLine.resize(lastBlock - out.base + 1);

        if (construct.kind == Construct::Fence || construct.kind == Construct::Code) {
            // Holder blocks (before/after the table) carry no source line;
            // skipping them lets placeCursor land in the code cell.
            for (int b = firstBlock; b <= lastBlock; ++b) {
                out.blockToLine[b - out.base] = -1;
            }
            for (int i = 0; i < codeBlocks.size(); ++i) {
                const int b = codeBlocks.at(i);
                if (b >= out.base && b - out.base < out.blockToLine.size()) {
                    out.blockToLine[b - out.base] = qMin(construct.last, construct.first + i);
                }
            }
        } else if (raw) {
            int block = firstBlock;
            for (int line = construct.first; line <= construct.last && block <= lastBlock; ++line, ++block) {
                out.blockToLine[block - out.base] = line;
            }
            for (; block <= lastBlock; ++block) {
                out.blockToLine[block - out.base] = construct.last;
            }
        } else if (construct.kind == Construct::Table) {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                const QTextBlock block = document()->findBlockByNumber(b);
                QTextCursor blockCursor(block);
                QTextTable *table = blockCursor.currentTable();
                if (!table) {
                    out.blockToLine[b - out.base] = construct.first;
                    continue;
                }
                const int row = table->cellAt(blockCursor).row();
                out.blockToLine[b - out.base] = qMin(construct.last, construct.first + (row == 0 ? 0 : row + 1));
            }
        } else {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                out.blockToLine[b - out.base] = construct.first;
            }
        }

        if (!raw) {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                const int line = out.blockToLine.at(b - out.base);
                if (line < 0 || m_renderedBlockFormats.contains(line)) {
                    continue;
                }
                QTextCursor blockCursor(document()->findBlockByNumber(b));
                m_renderedBlockFormats.insert(line, blockCursor.blockFormat());
            }
        }

        // Code tables always leave their empty after-block in place; the
        // next construct must use it, raw or not, or an extra blank line
        // appears and entering the block changes the document height.
        afterTable = construct.kind == Construct::Code
            || construct.kind == Construct::Fence
            || (!raw && construct.kind == Construct::Table);
        // The "gap below table" waits across blank lines for the next line
        // that has content; code bands sit flush.
        if (!raw && construct.kind == Construct::Table) {
            tableGapPending = true;
        } else if (constructHasText) {
            tableGapPending = false;
        }
    }
    return out;
}

void MarkdownEditor::applyLineHeights(int firstBlock, int lastBlock)
{
    // Blocks that set their own height (collapsed code-fence markers) keep it.
    QTextBlock block = document()->findBlockByNumber(firstBlock);
    for (int b = firstBlock; b <= lastBlock && block.isValid(); ++b, block = block.next()) {
        QTextBlockFormat format = block.blockFormat();
        if (format.lineHeightType() == QTextBlockFormat::SingleHeight) {
            format.setLineHeight(kLineHeightPercent, QTextBlockFormat::ProportionalHeight);
            QTextCursor(block).setBlockFormat(format);
        }
    }
}

void MarkdownEditor::updateRegionBlocks()
{
    m_regionFirstBlock = -1;
    m_regionLastBlock = -1;
    if (m_rawFirstLine >= 0) {
        for (int b = 0; b < m_blockToLine.size(); ++b) {
            const int line = m_blockToLine.at(b);
            if (line >= m_rawFirstLine && line <= m_rawLastLine) {
                if (m_regionFirstBlock < 0) {
                    m_regionFirstBlock = b;
                }
                m_regionLastBlock = b;
            }
        }
    }

    if (m_regionFirstBlock >= 0 && m_regionLastBlock >= m_regionFirstBlock) {
        const QTextBlock firstBlock = document()->findBlockByNumber(m_regionFirstBlock);
        const QTextBlock lastBlock = document()->findBlockByNumber(m_regionLastBlock);
        m_rawDocStart = firstBlock.position();
        m_rawDocEnd = lastBlock.position() + lastBlock.length() - 1;
    } else {
        m_rawDocStart = 0;
        m_rawDocEnd = -1;
    }
}

bool MarkdownEditor::rerenderRegion()
{
    // A cursor move only changes which constructs are raw. Re-render just
    // those (plus neighbours whose layout depends on them) instead of the
    // whole note. Anything else changed -> false, and the caller rebuilds.
    const int oldFirst = m_renderedRawFirst;
    const int oldLast = m_renderedRawLast;
    const int n = int(m_constructs.size());
    if (n == 0 || m_constructStart.size() != n || m_blockToLine.size() != document()->blockCount()) {
        return false;
    }
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    if (lines.size() != m_lines.size()) return false;
    const QVector<LineDecor> decor = computeDecor(lines);
    auto sameDecor = [](const LineDecor &a, const LineDecor &b) {
        return a.kind == b.kind && a.level == b.level && a.quoteDepth == b.quoteDepth
            && a.task == b.task && a.number == b.number && a.stripChars == b.stripChars;
    };
    for (int i = 0; i < lines.size(); ++i) {
        if (oldFirst >= 0 && i >= oldFirst && i <= oldLast) continue; // edited in place, re-rendered
        if (lines.at(i) != m_lines.at(i) || !sameDecor(decor.at(i), m_decor.at(i))) return false;
    }
    const QVector<Construct> constructs = layoutConstructs(lines, decor);
    if (constructs != m_constructs) return false;

    auto rawIn = [](const Construct &c, int first, int last) {
        return first >= 0 && c.first <= last && c.last >= first;
    };
    auto rawOld = [&](int k) { return rawIn(constructs.at(k), oldFirst, oldLast); };
    auto rawNew = [&](int k) { return rawIn(constructs.at(k), m_rawFirstLine, m_rawLastLine); };
    // Tables and code leave an after-block the next construct starts in, so
    // a segment never begins right after one or ends on one.
    auto leavesBlock = [&](int k, bool raw) {
        const Construct &c = constructs.at(k);
        return c.kind == Construct::Code || c.kind == Construct::Fence
            || (!raw && c.kind == Construct::Table);
    };
    // "Gap below a table" state before each construct, old and new.
    auto gaps = [&](const QStringList &text, auto raw) {
        QVector<bool> gap(n + 1, false);
        bool pending = false;
        for (int k = 0; k < n; ++k) {
            gap[k] = pending;
            const Construct &c = constructs.at(k);
            if (!raw(k) && c.kind == Construct::Table) pending = true;
            else if (!text.at(c.first).trimmed().isEmpty()) pending = false;
        }
        gap[n] = pending;
        return gap;
    };
    const QVector<bool> gapOld = gaps(m_lines, rawOld);
    const QVector<bool> gapNew = gaps(lines, rawNew);

    auto blank = [&](int k) { return lines.at(constructs.at(k).first).trimmed().isEmpty(); };
    QVector<QPair<int, int>> segments;
    for (int k = 0; k < n; ++k) {
        if (!rawOld(k) && !rawNew(k)) continue;
        int i = k, j = k;
        while (i > 0 && (leavesBlock(i - 1, rawOld(i - 1)) || leavesBlock(i - 1, rawNew(i - 1)))) --i;
        // A new block takes its char format from the end of the previous
        // construct: after a changed or blank construct, the next one must
        // be re-rendered too (text constructs end in explicit formats).
        while (j < n - 1
               && (leavesBlock(j, rawOld(j)) || leavesBlock(j, rawNew(j))
                   || gapOld[j + 1] != gapNew[j + 1] || rawOld(j + 1) || rawNew(j + 1)
                   || rawOld(j) || rawNew(j) || blank(j))) {
            ++j;
        }
        if (!segments.isEmpty() && i <= segments.last().second + 1) {
            segments.last().second = qMax(segments.last().second, j);
        } else {
            segments.append({i, j});
        }
        k = j;
    }
    if (segments.isEmpty()) return false;

    m_rebuilding = true;
    const int scrollValue = verticalScrollBar()->value();
    m_lines = lines;
    m_decor = decor;
    const bool undoWasEnabled = document()->isUndoRedoEnabled();
    document()->setUndoRedoEnabled(false);
    QTextCursor batch(document());
    batch.beginEditBlock();

    // Last segment first: earlier block numbers stay valid.
    for (int s = int(segments.size()) - 1; s >= 0; --s) {
        const int i = segments.at(s).first;
        const int j = segments.at(s).second;
        const int startBlock = m_constructStart.at(i);
        const int endBlock = j + 1 < n ? m_constructStart.at(j + 1) : document()->blockCount();
        const int firstLine = constructs.at(i).first;
        const int lastLine = constructs.at(j).last;
        for (auto it = m_scrollBlocks.begin(); it != m_scrollBlocks.end();) {
            if (it->firstLine >= firstLine && it->firstLine <= lastLine) {
                m_codeTables.remove(it->table);
                it = m_scrollBlocks.erase(it);
            } else {
                ++it;
            }
        }
        for (int line = firstLine; line <= lastLine; ++line) m_renderedBlockFormats.remove(line);

        // Remove from the separator before the segment (or the document
        // start) up to the separator before the next construct, leaving the
        // cursor where a full rebuild would be when it reached construct i.
        const int from = i == 0 ? 0 : document()->findBlockByNumber(startBlock).position() - 1;
        const int to = j + 1 < n ? document()->findBlockByNumber(endBlock).position() - 1
                                 : document()->characterCount() - 1;
        QTextCursor cursor(document());
        cursor.setPosition(from);
        // Removing a separator keeps the following block's formats; the
        // block before the segment must keep its own.
        const QTextBlockFormat keepBlock = i == 0 ? QTextBlockFormat() : cursor.blockFormat();
        const QTextCharFormat keepChars = i == 0 ? QTextCharFormat() : cursor.blockCharFormat();
        cursor.setPosition(to, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        cursor.setBlockFormat(keepBlock);
        cursor.setBlockCharFormat(keepChars);
        // A full rebuild reaches construct i with the empty char format it
        // set for a blank predecessor still current (nothing was inserted
        // since); after text it takes the format at the end of that text.
        if (i > 0 && blank(i - 1)) cursor.setCharFormat(QTextCharFormat());
        const int tail = document()->blockCount() - (cursor.blockNumber() + 1);
        bool afterTable = false;
        bool pending = gapNew.at(i);
        const RenderedRange range =
            renderConstructs(cursor, constructs, i, j, i == 0, afterTable, pending, tail);

        const int newCount = int(range.blockToLine.size());
        const int delta = newCount - (endBlock - startBlock);
        QVector<int> map;
        map.reserve(m_blockToLine.size() + delta);
        map << m_blockToLine.mid(0, startBlock) << range.blockToLine << m_blockToLine.mid(endBlock);
        m_blockToLine = map;
        for (int k = i; k <= j; ++k) m_constructStart[k] = range.constructStart.at(k - i);
        for (int k = j + 1; k < n; ++k) m_constructStart[k] += delta;
        applyLineHeights(startBlock, startBlock + newCount - 1);
    }

    std::sort(m_scrollBlocks.begin(), m_scrollBlocks.end(),
              [](const ScrollBlock &a, const ScrollBlock &b) { return a.firstLine < b.firstLine; });
    m_cells.clear();
    m_renderedRawFirst = m_rawFirstLine;
    m_renderedRawLast = m_rawLastLine;
    updateRegionBlocks();
    applyScrollFormats();
    batch.endEditBlock();
    document()->setUndoRedoEnabled(undoWasEnabled);
    document()->clearUndoRedoStacks();
    verticalScrollBar()->setValue(scrollValue);
    m_rebuilding = false;
    return true;
}

void MarkdownEditor::rebuild()
{
    m_rebuilding = true;

    const int scrollValue = verticalScrollBar()->value();
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    m_decor = computeDecor(lines);
    m_lines = lines;
    const QVector<Construct> constructs = layoutConstructs(lines, m_decor);

    m_scrollBlocks.clear(); // before clear(): documentSizeChanged may resize
    m_codeTables.clear();
    document()->clear();
    document()->setDefaultFont(font());
    measureColumn();
    applyColumnLayout();
    m_blockToLine.clear();
    m_cells.clear();
    m_renderedBlockFormats.clear();

    // One edit block for the whole rebuild: the layout hears one change at
    // the end instead of re-laying out after every inserted construct, and
    // no Qt undo records are kept (the editor has its own undo stack).
    const bool undoWasEnabled = document()->isUndoRedoEnabled();
    document()->setUndoRedoEnabled(false);
    QTextCursor cursor(document());
    cursor.beginEditBlock();
    cursor.movePosition(QTextCursor::Start);

    bool afterTable = false;
    bool tableGapPending = false;
    const RenderedRange range = renderConstructs(cursor, constructs, 0, int(constructs.size()) - 1,
                                                 true, afterTable, tableGapPending, 0);
    m_blockToLine = range.blockToLine;
    m_constructs = constructs;
    m_constructStart = range.constructStart;
    m_renderedRawFirst = m_rawFirstLine;
    m_renderedRawLast = m_rawLastLine;

    applyLineHeights(0, document()->blockCount() - 1);
    updateRegionBlocks();

    // Inside the edit block too: setting each table's format after layout
    // re-laid out the rest of the document per table (117 ms for 200 tables).
    applyScrollFormats();
    cursor.endEditBlock();
    document()->setUndoRedoEnabled(undoWasEnabled);
    document()->clearUndoRedoStacks();

    verticalScrollBar()->setValue(scrollValue);
    m_rebuilding = false;
}

bool MarkdownEditor::isTableSourceLine(int line) const
{
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    for (const Construct &construct : parseConstructs(lines)) {
        if (construct.kind == Construct::Table
            && line >= construct.first && line <= construct.last) {
            return true;
        }
    }
    return false;
}

bool MarkdownEditor::cursorInRenderedTableCell() const
{
    QTextTable *table = textCursor().currentTable();
    return !cursorInRawRegion() && table && !m_codeTables.contains(table);
}

void MarkdownEditor::rebuildCellMap()
{
    m_cells.clear();

    const QStringList lines = m_source.split(QLatin1Char('\n'));
    const QRegularExpression separator = tableSeparatorPattern();
    QVector<int> lineStarts;
    lineStarts.reserve(lines.size());
    int offset = 0;
    for (const QString &line : lines) {
        lineStarts.append(offset);
        offset += static_cast<int>(line.length()) + 1;
    }

    for (const Construct &construct : parseConstructs(lines)) {
        if (construct.kind != Construct::Table) {
            continue;
        }

        QSet<QTextTable *> tables;
        for (int b = 0; b < m_blockToLine.size(); ++b) {
            if (m_blockToLine.at(b) < construct.first
                || m_blockToLine.at(b) > construct.last) {
                continue;
            }
            QTextCursor cursor(document()->findBlockByNumber(b));
            if (QTextTable *table = cursor.currentTable()) {
                tables.insert(table);
            }
        }

        for (QTextTable *table : tables) {
            for (int row = 0; row < table->rows(); ++row) {
                const int sourceLine = (row == 0)
                    ? construct.first
                    : construct.first + 1 + row;
                if (sourceLine >= lines.size()) {
                    continue;
                }
                const QString text = lines.at(sourceLine);
                if (separator.match(text).hasMatch()) {
                    continue;
                }

                QVector<int> pipes;
                const bool hasLeading = text.trimmed().startsWith(QLatin1Char('|'));
                if (!hasLeading) {
                    pipes.append(-1);
                }
                for (int i = 0; i < text.length(); ++i) {
                    if (text.at(i) == QLatin1Char('|')) {
                        pipes.append(i);
                    }
                }
                if (!text.trimmed().endsWith(QLatin1Char('|'))) {
                    pipes.append(text.length());
                }

                for (int column = 0; column < table->columns(); ++column) {
                    if (column + 1 >= pipes.size()) {
                        break;
                    }
                    int from = qBound(0, pipes.at(column) + 1, text.length());
                    int to = qBound(from, pipes.at(column + 1), text.length());
                    while (from < to && text.at(from).isSpace()) {
                        ++from;
                    }
                    while (to > from && text.at(to - 1).isSpace()) {
                        --to;
                    }

                    const QTextTableCell cell = table->cellAt(row, column);
                    m_cells.append({cell.firstPosition(),
                                    cell.lastPosition() + 1,
                                    lineStarts.at(sourceLine) + from,
                                    lineStarts.at(sourceLine) + to});
                }
            }
        }
    }
}

void MarkdownEditor::pushUndoSnapshot()
{
    if (!m_undoStack.isEmpty() && m_undoStack.last().source == m_source) {
        return;
    }
    const QTextCursor cursor = textCursor();
    m_undoStack.append({m_source, m_rawFirstLine, cursor.positionInBlock()});
    m_redoStack.clear();
    if (m_undoStack.size() > kUndoLimit) {
        m_undoStack.removeFirst();
    }
}

int MarkdownEditor::documentPosition(int line, int column) const
{
    const int blockNumber = firstBlockForLine(line);
    if (blockNumber < 0) {
        return 0;
    }
    const QTextBlock block = document()->findBlockByNumber(blockNumber);
    return block.position() + qBound(0, column, qMax(0, block.length() - 1));
}

bool MarkdownEditor::ensureSelectionRaw(QTextCursor &cursor)
{
    if (!cursor.hasSelection()) {
        return true;
    }

    const QTextDocument *doc = document();
    const int startPos = cursor.selectionStart();
    const int endPos = qMax(startPos, cursor.selectionEnd() - 1);
    const QTextBlock startBlock = doc->findBlock(startPos);
    const QTextBlock endBlock = doc->findBlock(endPos);
    int startLine = lineForBlock(startBlock.blockNumber());
    int endLine = lineForBlock(endBlock.blockNumber());
    if (startLine < 0 || endLine < 0) {
        return false;
    }

    int first = qMin(startLine, endLine);
    int last = qMax(startLine, endLine);
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    for (const Construct &construct : parseConstructs(lines)) {
        if (construct.first <= last && construct.last >= first) {
            first = qMin(first, construct.first);
            last = qMax(last, construct.last);
        }
    }

    if (first != m_rawFirstLine || last != m_rawLastLine) {
        const int startColumn = startPos - startBlock.position();
        const int endColumn = cursor.selectionEnd() - endBlock.position();
        switchRegion(first, last, startLine, startColumn);

        QTextCursor selection(document());
        selection.setPosition(documentPosition(startLine, startColumn));
        selection.setPosition(documentPosition(endLine, endColumn), QTextCursor::KeepAnchor);
        setTextCursor(selection);
        cursor = textCursor();
    }
    return true;
}

void MarkdownEditor::applyDocumentChange(int position, int charsRemoved, int charsAdded)
{
    for (int i = 0; i < m_cells.size(); ++i) {
        CellMap &cell = m_cells[i];
        if (position < cell.docStart || position + charsRemoved > cell.docEnd) {
            continue;
        }

        QString added;
        added.reserve(charsAdded);
        for (int j = 0; j < charsAdded; ++j) {
            const QChar ch = document()->characterAt(position + j);
            added.append(ch == QChar::ParagraphSeparator ? QLatin1Char('\n') : ch);
        }

        const int sourcePosition = cell.sourceStart + (position - cell.docStart);
        const int delta = charsAdded - charsRemoved;
        pushUndoSnapshot();
        m_source.replace(sourcePosition, charsRemoved, added);

        for (int j = 0; j < m_cells.size(); ++j) {
            CellMap &other = m_cells[j];
            if (j == i) {
                other.docEnd += delta;
                other.sourceEnd += delta;
            } else if (other.docStart > cell.docStart) {
                other.docStart += delta;
                other.docEnd += delta;
                other.sourceStart += delta;
                other.sourceEnd += delta;
            }
        }

        emit sourceEdited(sourcePosition, charsRemoved, int(added.size()));
        emit sourceChanged();
        return;
    }

    if (m_rawFirstLine < 0 || m_regionFirstBlock < 0 || m_regionLastBlock < m_regionFirstBlock) {
        m_rebuilding = true;
        rebuild();
        m_rebuilding = false;
        return;
    }

    const int rawDocStart = m_rawDocStart;
    const int rawDocEnd = m_rawDocEnd;
    if (position < rawDocStart || position + charsRemoved > rawDocEnd + 1) {
        m_rebuilding = true;
        rebuild();
        m_rebuilding = false;
        return;
    }

    QStringList lines = m_source.split(QLatin1Char('\n'));
    int sourceStart = 0;
    for (int i = 0; i < m_rawFirstLine && i < lines.size(); ++i) {
        sourceStart += static_cast<int>(lines.at(i).length()) + 1;
    }

    QString added;
    added.reserve(charsAdded);
    for (int i = 0; i < charsAdded; ++i) {
        const QChar ch = document()->characterAt(position + i);
        added.append(ch == QChar::ParagraphSeparator ? QLatin1Char('\n') : ch);
    }

    pushUndoSnapshot();
    if (stripInternalChars(added)) {
        // Structure (a table/frame) got into the raw region, e.g. via drag
        // and drop. Keep only its text and re-render from the source.
        m_source.replace(sourceStart + (position - rawDocStart), charsRemoved, added);
        m_rebuilding = true;
        rebuild();
        m_rebuilding = false;
        emit sourceEdited(-1, 0, 0);
        emit sourceChanged();
        return;
    }
    const int sourcePosition = sourceStart + (position - rawDocStart);
    m_source.replace(sourcePosition, charsRemoved, added);
    m_rawDocEnd += charsAdded - charsRemoved;
    emit sourceEdited(sourcePosition, charsRemoved, int(added.size()));
    emit sourceChanged();
}

void MarkdownEditor::onCursorMoved()
{
    if (m_rebuilding || m_rawFirstLine < 0) {
        return;
    }
    const QTextCursor cursor = textCursor();
    if (cursor.hasSelection()) {
        return;
    }

    const int line = lineForBlock(cursor.block().blockNumber());
    if (line < 0 || (line >= m_rawFirstLine && line <= m_rawLastLine)) {
        return;
    }
    if (isTableSourceLine(line)) {
        rebuildCellMap();
        return;
    }

    const QStringList lines = m_source.split(QLatin1Char('\n'));
    if (line >= lines.size()) {
        return;
    }

    const QVector<Construct> constructs = parseConstructs(lines);
    for (const Construct &construct : constructs) {
        if (line < construct.first || line > construct.last) {
            continue;
        }
        int column = 0;
        if (construct.first == construct.last) {
            const int blockLength = qMax(1, cursor.block().length() - 1);
            column = qBound(0,
                            static_cast<int>(qreal(cursor.positionInBlock())
                                             * lines.at(line).length() / blockLength),
                            static_cast<int>(lines.at(line).length()));
        }
        switchRegion(construct.first, construct.last, line, column);
        break;
    }
}

void MarkdownEditor::switchRegion(int firstLine, int lastLine, int cursorLine, int column)
{
    const int lineCount = m_source.count(QLatin1Char('\n')) + 1;
    firstLine = qBound(0, firstLine, lineCount - 1);
    lastLine = qBound(firstLine, lastLine, lineCount - 1);
    cursorLine = qBound(firstLine, cursorLine, lastLine);

    if (firstLine == m_rawFirstLine && lastLine == m_rawLastLine) {
        placeCursor(cursorLine, column);
        return;
    }

    m_sourceAtRegionStart = m_source;

    m_rawFirstLine = firstLine;
    m_rawLastLine = lastLine;
    if (qEnvironmentVariableIsSet("MYELIN_FULL_REBUILD") || !rerenderRegion()) {
        rebuild();
    }
    placeCursor(cursorLine, column);
    ensureCursorVisible();
}

void MarkdownEditor::openRegionForLine(int line, int column)
{
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    const QVector<Construct> constructs = parseConstructs(lines);
    for (const Construct &construct : constructs) {
        if (line >= construct.first && line <= construct.last) {
            switchRegion(construct.first, construct.last, line, column);
            return;
        }
    }
}

bool MarkdownEditor::cursorInRawRegion() const
{
    if (m_rawFirstLine < 0) {
        return false;
    }
    const QTextCursor cursor = textCursor();
    const int position = cursor.hasSelection() ? cursor.selectionStart() : cursor.position();
    // Use document positions rather than the block->line map: a freshly
    // inserted blank line has no map entry yet and must still be editable.
    return position >= m_rawDocStart && position <= m_rawDocEnd;
}

void MarkdownEditor::mergeWithPreviousLine()
{
    if (m_rawFirstLine <= 0) {
        return;
    }
    pushUndoSnapshot();
    const int joinLine = m_rawFirstLine - 1;
    QStringList lines = m_source.split(QLatin1Char('\n'));
    const int previousLength = static_cast<int>(lines.at(joinLine).length());
    lines[joinLine] += lines.at(joinLine + 1);
    lines.removeAt(joinLine + 1);
    m_source = lines.join(QLatin1Char('\n'));
    m_rawFirstLine = -1;
    m_rawLastLine = -1;
    openRegionForLine(joinLine, previousLength);
    emit sourceEdited(-1, 0, 0);
    emit sourceChanged();
}

void MarkdownEditor::mergeWithNextLine()
{
    pushUndoSnapshot();
    QStringList lines = m_source.split(QLatin1Char('\n'));
    if (m_rawLastLine + 1 >= lines.size()) {
        return;
    }
    const int joinColumn = static_cast<int>(lines.at(m_rawLastLine).length());
    const int line = m_rawLastLine;
    lines[line] += lines.at(line + 1);
    lines.removeAt(line + 1);
    m_source = lines.join(QLatin1Char('\n'));
    m_rawFirstLine = -1;
    m_rawLastLine = -1;
    openRegionForLine(line, joinColumn);
    emit sourceEdited(-1, 0, 0);
    emit sourceChanged();
}

bool MarkdownEditor::isEditKey(QKeyEvent *event) const
{
    const int key = event->key();
    if (key == Qt::Key_Backspace || key == Qt::Key_Delete
        || key == Qt::Key_Return || key == Qt::Key_Enter
        || key == Qt::Key_Tab) {
        return true;
    }
    if (event->matches(QKeySequence::Paste)) {
        return true;
    }
    return !event->text().isEmpty()
        && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
}

int MarkdownEditor::lineForBlock(int blockNumber) const
{
    if (blockNumber < 0 || blockNumber >= m_blockToLine.size()) {
        return -1;
    }
    return m_blockToLine.at(blockNumber);
}

int MarkdownEditor::firstBlockForLine(int line) const
{
    for (int i = 0; i < m_blockToLine.size(); ++i) {
        if (m_blockToLine.at(i) == line) {
            return i;
        }
    }
    return -1;
}

void MarkdownEditor::placeCursor(int line, int column)
{
    const int blockNumber = firstBlockForLine(line);
    if (blockNumber < 0) {
        return;
    }
    const QTextBlock block = document()->findBlockByNumber(blockNumber);
    QTextCursor cursor(block);
    cursor.movePosition(QTextCursor::StartOfBlock);
    const int offset = qBound(0, column, qMax(0, block.length() - 1));
    cursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, offset);
    setTextCursor(cursor);
}

void MarkdownEditor::keyPressEvent(QKeyEvent *event)
{
    if (m_rebuilding) {
        QTextEdit::keyPressEvent(event);
        return;
    }

    if (event->matches(QKeySequence::Undo)) {
        if (!m_undoStack.isEmpty()) {
            m_redoStack.append({m_source, m_rawFirstLine, textCursor().positionInBlock()});
            const UndoSnapshot snapshot = m_undoStack.takeLast();
            m_source = snapshot.source;
            m_sourceAtRegionStart = m_source;
            m_rawFirstLine = snapshot.line;
            m_rawLastLine = snapshot.line;
            rebuild();
            placeCursor(snapshot.line, snapshot.column);
            emit sourceEdited(-1, 0, 0);
            emit sourceChanged();
        }
        event->accept();
        return;
    }

    if (event->matches(QKeySequence::Redo)
        || (event->key() == Qt::Key_Z
            && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier))) {
        if (!m_redoStack.isEmpty()) {
            const UndoSnapshot snapshot = m_redoStack.takeLast();
            m_undoStack.append({m_source, m_rawFirstLine, textCursor().positionInBlock()});
            m_source = snapshot.source;
            m_sourceAtRegionStart = m_source;
            m_rawFirstLine = snapshot.line;
            m_rawLastLine = snapshot.line;
            rebuild();
            placeCursor(snapshot.line, snapshot.column);
            emit sourceEdited(-1, 0, 0);
            emit sourceChanged();
        }
        event->accept();
        return;
    }

    QTextCursor cursor = textCursor();
    const bool editKey = isEditKey(event);
    const bool inTableCell = cursorInRenderedTableCell();

    if (inTableCell && editKey
        && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Tab)) {
        event->accept();
        return;
    }
    if (inTableCell && editKey && cursor.hasSelection()) {
        bool insideOneCell = false;
        for (const CellMap &cell : m_cells) {
            if (cursor.selectionStart() >= cell.docStart
                && cursor.selectionEnd() <= cell.docEnd) {
                insideOneCell = true;
                break;
            }
        }
        if (!insideOneCell) {
            event->accept();
            return;
        }
    }

    // Selections can span rendered lines. Expand the raw region to cover
    // every line in the selection before letting QTextEdit edit it.
    if (editKey && cursor.hasSelection() && !ensureSelectionRaw(cursor)) {
        event->accept();
        return;
    }

    if (!cursorInRawRegion() && !inTableCell && editKey) {
        const int line = lineForBlock(cursor.block().blockNumber());
        if (line >= 0) {
            const QStringList lines = m_source.split(QLatin1Char('\n'));
            int column = 0;
            if (line < lines.size()) {
                const int blockLength = qMax(1, cursor.block().length() - 1);
                column = qBound(0,
                                static_cast<int>(qreal(cursor.positionInBlock())
                                                 * lines.at(line).length() / blockLength),
                                static_cast<int>(lines.at(line).length()));
            }
            openRegionForLine(line, column);
        }
    }

    if (!cursorInRawRegion() && !inTableCell) {
        if (editKey) {
            event->accept();
            return;
        }
        QTextEdit::keyPressEvent(event);
        return;
    }

    const QTextCursor current = textCursor();
    if (current.hasSelection()) {
        const QTextBlock firstBlock = document()->findBlockByNumber(m_regionFirstBlock);
        const QTextBlock lastBlock = document()->findBlockByNumber(m_regionLastBlock);
        const int regionStart = firstBlock.position();
        const int regionEnd = lastBlock.position() + lastBlock.length() - 1;
        if (editKey && (current.selectionStart() < regionStart || current.selectionEnd() > regionEnd)) {
            event->accept();
            return;
        }
    } else if (current.block().blockNumber() == m_regionFirstBlock
               && event->key() == Qt::Key_Backspace
               && current.position() == current.block().position()) {
        mergeWithPreviousLine();
        return;
    } else if (current.block().blockNumber() == m_regionLastBlock
               && event->key() == Qt::Key_Delete
               && current.position() == current.block().position() + current.block().length() - 1) {
        mergeWithNextLine();
        return;
    }

    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        // QTextEdit's Enter at the end of an existing blank block merely
        // replaces one block separator with another. Insert a block
        // explicitly so a new empty line is actually created.
        textCursor().insertBlock();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Tab) {
        QKeyEvent tabEvent(QEvent::KeyPress, Qt::Key_Tab,
                           Qt::NoModifier, QStringLiteral("\t"));
        QTextEdit::keyPressEvent(&tabEvent);
        return;
    }

    QTextEdit::keyPressEvent(event);
}
void MarkdownEditor::paintEvent(QPaintEvent *event)
{
    QTextEdit::paintEvent(event);

    QPainter painter(viewport());
    painter.setFont(document()->defaultFont());
    const QFontMetrics metrics = painter.fontMetrics();
    // Derive document->viewport translation from a known block instead of
    // using scrollbar values (their units do not match document pixels).
    const QPointF offset = documentOffset();
    // Only blocks inside the viewport, and no Markdown parsing: everything
    // comes from m_decor (computed once per rebuild). Painting used to split
    // the whole source and run regexes over every block on every paint.
    const int top = static_cast<int>(offset.y());
    const int bottom = top + viewport()->height();
    QTextBlock block = cursorForPosition(QPoint(0, 0)).block();
    // Step back to the start of a quote run so bars connect at the top edge.
    for (; block.isValid(); block = block.next()) {
        const QRectF rect = document()->documentLayout()->blockBoundingRect(block);
        if (rect.top() > bottom) {
            break;
        }
        if (QTextCursor(block).currentTable() != nullptr) {
            continue;
        }
        const int line = lineForBlock(block.blockNumber());
        if (line < 0 || line >= m_decor.size()) {
            continue;
        }
        const LineDecor &decor = m_decor.at(line);
        const bool raw = m_rawFirstLine >= 0 && line >= m_rawFirstLine && line <= m_rawLastLine;
        const qreal y = rect.top() - offset.y();
        // Real baseline of the block's first laid-out line (fonts differ for
        // headings, and margins shift it).
        const QTextLayout *layout = block.layout();
        const int baseline = layout && layout->lineCount() > 0
            ? static_cast<int>(y + layout->position().y() - rect.top() + layout->lineAt(0).y()
                               + layout->lineAt(0).ascent())
            : static_cast<int>(y) + metrics.ascent();

        if (raw && decor.kind == LineDecor::Heading && line < m_lines.size()
            && m_lines.at(line).trimmed().startsWith(QLatin1Char('#'))) {
            painter.setPen(m_markupFormat.foreground().color());
            const qreal gutterX = qMax<qreal>(4, m_columnInset + 24 - 20);
            painter.drawText(QPointF(gutterX, baseline), QString(decor.level, QLatin1Char('#')));
            continue;
        }

        if (decor.kind == LineDecor::Quote) {
            // One bar per nesting level. Bars reach down to the next line's
            // top (when it is also quoted), so extra line spacing can't leave gaps.
            qreal height = rect.height();
            const QTextBlock next = block.next();
            if (next.isValid()) {
                const int nextLine = lineForBlock(next.blockNumber());
                if (nextLine >= 0 && nextLine < m_decor.size()
                    && m_decor.at(nextLine).kind == LineDecor::Quote) {
                    height = document()->documentLayout()->blockBoundingRect(next).top() - rect.top();
                }
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(Theme::BorderHi);
            for (int d = 0; d < decor.quoteDepth; ++d) {
                const qreal x = m_columnInset + 24 + 18 * d + 2;
                painter.drawRect(QRectF(x, y, 3, height));
            }
            continue;
        }

        if (decor.kind == LineDecor::List) {
            const qreal x = m_columnInset + 24 + 40 + 24 * decor.level - 22;
            if (raw && line < m_lines.size()) {
                // Editing: show the source marker (e.g. "-", "12.", "- [x]")
                // dimmed in the bullet's place; the text stays aligned.
                QString marker = m_lines.at(line).left(decor.stripChars).trimmed();
                painter.setPen(m_markupFormat.foreground().color());
                painter.drawText(QPointF(x + 14 - metrics.horizontalAdvance(marker), baseline), marker);
                continue;
            }
            if (decor.task >= 0) {
                // Checkbox instead of a bullet.
                const QRectF box(x, baseline - metrics.ascent() + 2, metrics.ascent() - 2, metrics.ascent() - 2);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(QPen(decor.task ? Theme::Violet : Theme::TextMuted, 1.4));
                painter.setBrush(decor.task ? Theme::Violet : Qt::transparent);
                painter.drawRoundedRect(box, 3, 3);
                if (decor.task) {
                    painter.setPen(QPen(Theme::Text, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    const QPointF p1(box.left() + box.width() * 0.22, box.top() + box.height() * 0.52);
                    const QPointF p2(box.left() + box.width() * 0.42, box.top() + box.height() * 0.72);
                    const QPointF p3(box.left() + box.width() * 0.78, box.top() + box.height() * 0.30);
                    painter.drawPolyline(QPolygonF{p1, p2, p3});
                }
                painter.setRenderHint(QPainter::Antialiasing, false);
            } else if (decor.number >= 0) {
                const QString label = QString::number(decor.number) + QLatin1Char('.');
                painter.setPen(palette().color(QPalette::Text));
                painter.drawText(QPointF(x + 14 - metrics.horizontalAdvance(label), baseline), label);
            } else {
                static const QString bullets[] = {QStringLiteral("•"), QStringLiteral("◦"), QStringLiteral("▪")};
                painter.setPen(palette().color(QPalette::Text));
                painter.drawText(QPointF(x, baseline), bullets[decor.level % 3]);
            }
        }
    }

    paintScrollBars(painter);

    // The hint belongs at the writing position, not the frame edge: Qt's
    // placeholder would sit left of the centred column.
    if (document()->isEmpty() && !m_placeholder.isEmpty()) {
        // An empty document has no block inside the centred frame, so its
        // cursor rect still sits at the frame margin. Use the column origin.
        const QRect caret = cursorRect(QTextCursor(document()));
        painter.setFont(document()->defaultFont());
        const QFontMetrics fm = painter.fontMetrics();
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(QPointF(24 + m_columnInset, caret.top() + fm.ascent()), m_placeholder);
    }

    // Qt narrows the caret to ~1px when it sits on the hidden 1pt markup
    // characters. Draw it ourselves at a constant width and height.
    if (hasFocus()) {
        const QRect caret = cursorRect(textCursor());
        if (caret.height() > 0) {
            const int height = QFontMetrics(document()->defaultFont()).height();
            painter.fillRect(QRect(caret.left(), caret.top(), 2, height), Theme::Brand);
        }
    }
}
// ===================== Formatting (toolbar & shortcuts) =====================
//
// All operations rewrite the Markdown source and re-select the result, so a
// toolbar action is indistinguishable from typing the symbols by hand.

namespace {
const QRegularExpression &blockPrefixPattern()
{
    // indent, then one block prefix: heading, quote, task, bullet or number.
    static const QRegularExpression pattern(QStringLiteral(
        "^([ \\t]*)(#{1,6}[ \\t]+|>[ ]?|[-*+][ \\t]+\\[[ xX]\\][ \\t]+|[-*+][ \\t]+|\\d{1,9}[.)][ \\t]+)?"));
    return pattern;
}

bool isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('\'');
}

QString markerFor(MarkdownEditor::Inline style)
{
    switch (style) {
    case MarkdownEditor::Inline::Bold: return QStringLiteral("**");
    case MarkdownEditor::Inline::Italic: return QStringLiteral("*");
    case MarkdownEditor::Inline::Strike: return QStringLiteral("~~");
    case MarkdownEditor::Inline::Code: return QStringLiteral("`");
    }
    return {};
}

// Number of `c` characters immediately left of `pos` / right from `pos`.
int runLeft(const QString &s, int pos, QChar c)
{
    int n = 0;
    while (pos - n - 1 >= 0 && s.at(pos - n - 1) == c) ++n;
    return n;
}
int runRight(const QString &s, int pos, QChar c)
{
    int n = 0;
    while (pos + n < s.size() && s.at(pos + n) == c) ++n;
    return n;
}

// Is [from, to) of `text` wrapped by `style`'s markers? Handles *** runs.
bool isWrapped(const QString &text, int from, int to, MarkdownEditor::Inline style)
{
    if (style == MarkdownEditor::Inline::Bold || style == MarkdownEditor::Inline::Italic) {
        const int l = runLeft(text, from, QLatin1Char('*'));
        const int r = runRight(text, to, QLatin1Char('*'));
        const int n = qMin(l, r);
        if (style == MarkdownEditor::Inline::Bold) return n >= 2;
        if (n == 1 || n == 3) return true;
        const int lu = runLeft(text, from, QLatin1Char('_'));
        const int ru = runRight(text, to, QLatin1Char('_'));
        return qMin(lu, ru) == 1;
    }
    const QString m = markerFor(style);
    return from >= m.size() && text.mid(from - m.size(), m.size()) == m && text.mid(to, m.size()) == m;
}

// Toggle state at `column` of one line: inside an unclosed-before/closed-after
// span of the marker.
bool spanActiveAt(const QString &line, int column, const QString &marker, bool single)
{
    int before = 0;
    int i = 0;
    while (i < column && i < line.size()) {
        if (line.mid(i, marker.size()) == marker) {
            if (single) {
                // a lone '*' (not part of ** pairs) toggles italic
                const int run = runRight(line, i, marker.at(0));
                if (run % 2 == 1) ++before;
                i += run;
                continue;
            }
            ++before;
            i += int(marker.size());
            continue;
        }
        ++i;
    }
    if (before % 2 == 0) return false;
    // ...and closed somewhere after the caret
    for (int j = column; j < line.size(); ++j) {
        if (line.mid(j, marker.size()) == marker) {
            if (!single) return true;
            const int run = runRight(line, j, marker.at(0));
            if (run % 2 == 1) return true;
            j += run - 1;
        }
    }
    return false;
}
} // namespace

void MarkdownEditor::lineColumn(const QString &source, int offset, int &line, int &column)
{
    offset = qBound(0, offset, int(source.size()));
    line = int(QStringView(source).left(offset).count(QLatin1Char('\n')));
    const int lineStart = int(source.lastIndexOf(QLatin1Char('\n'), offset - 1)) + 1;
    column = offset - lineStart;
}

int MarkdownEditor::sourceOffset(int documentPos) const
{
    const QTextBlock block = document()->findBlock(documentPos);
    int line = lineForBlock(block.blockNumber());
    if (line < 0) line = m_rawFirstLine;
    if (line < 0) return 0;
    int offset = 0;
    for (int l = 0, i = 0; l < line && i < m_source.size(); ++i) {
        if (m_source.at(i) == QLatin1Char('\n')) {
            ++l;
            offset = i + 1;
        }
    }
    const int lineEnd = int(m_source.indexOf(QLatin1Char('\n'), offset));
    const int lineLength = (lineEnd < 0 ? int(m_source.size()) : lineEnd) - offset;
    return offset + qBound(0, documentPos - block.position(), lineLength);
}

bool MarkdownEditor::selectionInSource(int &from, int &to)
{
    QTextCursor cursor = textCursor();
    if (!ensureSelectionRaw(cursor)) return false;
    cursor = textCursor();
    if (!cursor.hasSelection() && !cursorInRawRegion()) {
        // Caret on a rendered line: open it first (same as clicking it).
        const int line = lineForBlock(cursor.block().blockNumber());
        if (line < 0) return false;
        openRegionForLine(line, cursor.positionInBlock());
        cursor = textCursor();
    }
    from = sourceOffset(cursor.selectionStart());
    to = sourceOffset(cursor.selectionEnd());
    return true;
}

void MarkdownEditor::commitFormatting(const QString &source, int selectFrom, int selectTo)
{
    if (source == m_source) return;
    pushUndoSnapshot();
    m_redoStack.clear();
    m_source = source;
    int line1, col1, line2, col2;
    lineColumn(m_source, selectFrom, line1, col1);
    lineColumn(m_source, selectTo, line2, col2);
    // Raw region = every construct the new selection touches.
    int first = line1, last = line2;
    for (const Construct &c : parseConstructs(m_source.split(QLatin1Char('\n')))) {
        if (c.first <= last && c.last >= first) {
            first = qMin(first, c.first);
            last = qMax(last, c.last);
        }
    }
    m_rawFirstLine = -1; // force the rebuild in switchRegion
    m_rawLastLine = -1;
    switchRegion(first, last, line1, col1);
    QTextCursor cursor(document());
    cursor.setPosition(documentPosition(line1, col1));
    if (selectTo != selectFrom) {
        cursor.setPosition(documentPosition(line2, col2), QTextCursor::KeepAnchor);
    }
    setTextCursor(cursor);
    emit sourceEdited(-1, 0, 0);
    emit sourceChanged();
    emit formatStateChanged();
}

void MarkdownEditor::toggleInline(Inline style)
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QString s = m_source;
    const QString m = markerFor(style);
    const int len = int(m.size());

    if (from == to) {
        // No selection: act on the word under the caret, like a word processor.
        int a = from, b = to;
        while (a > 0 && isWordChar(s.at(a - 1))) --a;
        while (b < s.size() && isWordChar(s.at(b))) ++b;
        if (a == b) {
            // Nowhere to apply it: insert an empty pair, caret in between.
            s.insert(from, m + m);
            commitFormatting(s, from + len, from + len);
            return;
        }
        from = a;
        to = b;
    }

    // Selection that includes its own markers (e.g. user selected "**x**").
    if (to - from >= 2 * len && s.mid(from, len) == m && s.mid(to - len, len) == m
        && (style != Inline::Italic || s.mid(from, 2) != QLatin1String("**"))) {
        s.remove(to - len, len);
        s.remove(from, len);
        commitFormatting(s, from, to - 2 * len);
        return;
    }

    // Per line: inline formatting can't span paragraphs in Markdown.
    struct Segment { int a, b; };
    QVector<Segment> segments;
    for (int start = from; start <= to;) {
        int end = int(s.indexOf(QLatin1Char('\n'), start));
        if (end < 0 || end > to) end = to;
        int a = start, b = end;
        // Skip a block prefix at line start, and surrounding spaces.
        if (a == 0 || s.at(a - 1) == QLatin1Char('\n')) {
            const auto prefix = blockPrefixPattern().match(s.mid(a, b - a));
            a += int(prefix.capturedEnd(0));
        }
        while (a < b && s.at(a).isSpace()) ++a;
        while (b > a && s.at(b - 1).isSpace()) --b;
        if (a < b) segments.append({a, b});
        if (end >= to) break;
        start = end + 1;
    }
    if (segments.isEmpty()) return;

    const bool remove = isWrapped(s, segments.first().a, segments.first().b, style);
    int delta = 0;      // total length change
    int firstCut = len; // marker length removed/added at the first segment
    // Edit from the end so earlier offsets stay valid.
    for (int i = int(segments.size()) - 1; i >= 0; --i) {
        const Segment seg = segments.at(i);
        int cut = len;
        if (remove) {
            if (!isWrapped(s, seg.a, seg.b, style)) continue;
            if (style == Inline::Italic && runLeft(s, seg.a, QLatin1Char('*')) == 0) {
                cut = 1; // _italic_
            }
            s.remove(seg.b, cut);
            s.remove(seg.a - cut, cut);
            delta -= 2 * cut;
        } else {
            s.insert(seg.b, m);
            s.insert(seg.a, m);
            delta += 2 * len;
        }
        if (i == 0) firstCut = cut;
    }
    // Keep the same text selected.
    const Segment first = segments.first();
    const Segment last = segments.last();
    const int newFrom = remove ? first.a - firstCut : first.a + len;
    const int newTo = remove ? last.b - (2 * int(segments.size()) - 1) * firstCut
                             : last.b + (2 * int(segments.size()) - 1) * len;
    commitFormatting(s, newFrom, qMax(newFrom, newTo));
}

void MarkdownEditor::setBlockStyle(BlockStyle style, int headingLevel)
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QStringList lines = m_source.split(QLatin1Char('\n'));
    int firstLine, c1, lastLine, c2;
    lineColumn(m_source, from, firstLine, c1);
    lineColumn(m_source, to, lastLine, c2);
    if (lastLine > firstLine && c2 == 0) --lastLine; // selection ending at a line start

    auto currentStyle = [](const QString &prefix, int &level) {
        const QString p = prefix.trimmed();
        level = 0;
        if (p.startsWith(QLatin1Char('#'))) { level = int(p.size()); return BlockStyle::Heading; }
        if (p.startsWith(QLatin1Char('>'))) return BlockStyle::Quote;
        if (p.contains(QLatin1Char('['))) return BlockStyle::Task;
        if (!p.isEmpty() && p.at(0).isDigit()) return BlockStyle::Numbered;
        if (!p.isEmpty()) return BlockStyle::Bullet;
        return BlockStyle::Paragraph;
    };

    // Toggle: if every non-empty line already has this style, go back to text.
    bool allAlready = true;
    for (int l = firstLine; l <= lastLine; ++l) {
        if (lines.at(l).trimmed().isEmpty()) continue;
        int level = 0;
        const auto m = blockPrefixPattern().match(lines.at(l));
        if (currentStyle(m.captured(2), level) != style
            || (style == BlockStyle::Heading && level != headingLevel)) {
            allAlready = false;
        }
    }
    if (allAlready && style != BlockStyle::Paragraph) style = BlockStyle::Paragraph;

    int caretShift = 0;
    int number = 1;
    for (int l = firstLine; l <= lastLine; ++l) {
        QString &line = lines[l];
        if (line.trimmed().isEmpty() && firstLine != lastLine) continue;
        const auto m = blockPrefixPattern().match(line);
        const QString indent = m.captured(1);
        const QString body = line.mid(m.capturedEnd(0));
        QString prefix;
        switch (style) {
        case BlockStyle::Paragraph: break;
        case BlockStyle::Heading: prefix = QString(qBound(1, headingLevel, 6), QLatin1Char('#')) + QLatin1Char(' '); break;
        case BlockStyle::Bullet: prefix = QStringLiteral("- "); break;
        case BlockStyle::Numbered: prefix = QString::number(number++) + QStringLiteral(". "); break;
        case BlockStyle::Task: prefix = QStringLiteral("- [ ] "); break;
        case BlockStyle::Quote: prefix = QStringLiteral("> "); break;
        }
        // Headings and quotes don't nest by indentation; lists keep it.
        const bool keepIndent = style == BlockStyle::Bullet || style == BlockStyle::Numbered
            || style == BlockStyle::Task;
        const QString rebuilt = (keepIndent ? indent : QString()) + prefix + body;
        if (l == firstLine) caretShift = int(rebuilt.size() - line.size());
        line = rebuilt;
    }
    const QString source = lines.join(QLatin1Char('\n'));
    // Keep the caret on the same text it was on.
    int offset = 0;
    for (int l = 0; l < firstLine; ++l) offset += int(lines.at(l).size()) + 1;
    const int caret = qBound(offset, from + caretShift, offset + int(lines.at(firstLine).size()));
    const int end = to == from ? caret : int(source.size()) - (int(m_source.size()) - to);
    commitFormatting(source, caret, qMax(caret, qMin(end, int(source.size()))));
}

void MarkdownEditor::insertLink(const QString &url)
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QString s = m_source;
    const QString text = from == to ? QStringLiteral("link text") : s.mid(from, to - from);
    const QString link = QLatin1Char('[') + text + QStringLiteral("](") + url + QLatin1Char(')');
    s.replace(from, to - from, link);
    // Select the link text so it can be typed over.
    commitFormatting(s, from + 1, from + 1 + int(text.size()));
}

void MarkdownEditor::insertCodeBlock()
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QString s = m_source;
    const int lineStart = int(s.lastIndexOf(QLatin1Char('\n'), from - 1)) + 1;
    int lineEnd = int(s.indexOf(QLatin1Char('\n'), qMax(to - (to > from ? 1 : 0), from)));
    if (lineEnd < 0) lineEnd = int(s.size());
    const QString body = s.mid(lineStart, lineEnd - lineStart);
    const QString block = QStringLiteral("```\n") + body + QStringLiteral("\n```");
    s.replace(lineStart, lineEnd - lineStart, block);
    commitFormatting(s, lineStart + 4, lineStart + 4 + int(body.size()));
}

void MarkdownEditor::insertTable(int rows, int columns)
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QString s = m_source;
    QStringList out;
    QStringList header, rule, empty;
    for (int c = 0; c < columns; ++c) {
        header << QStringLiteral(" Column %1 ").arg(c + 1);
        rule << QStringLiteral("---");
        empty << QStringLiteral("  ");
    }
    out << QLatin1Char('|') + header.join(QLatin1Char('|')) + QLatin1Char('|');
    out << QLatin1Char('|') + rule.join(QLatin1Char('|')) + QLatin1Char('|');
    for (int r = 0; r < rows; ++r) out << QLatin1Char('|') + empty.join(QLatin1Char('|')) + QLatin1Char('|');
    // On its own lines, after the current one.
    int lineEnd = int(s.indexOf(QLatin1Char('\n'), to));
    if (lineEnd < 0) lineEnd = int(s.size());
    const bool lineEmpty = s.mid(s.lastIndexOf(QLatin1Char('\n'), from - 1) + 1,
                                 lineEnd - (s.lastIndexOf(QLatin1Char('\n'), from - 1) + 1)).trimmed().isEmpty();
    const QString lead = lineEmpty ? QString() : QStringLiteral("\n\n");
    const QString table = out.join(QLatin1Char('\n'));
    s.insert(lineEnd, lead + table + (lineEnd < s.size() ? QStringLiteral("\n") : QString()));
    const int cell = lineEnd + int(lead.size()) + 2; // inside "Column 1"
    commitFormatting(s, cell, cell + 8);
}

void MarkdownEditor::insertHorizontalRule()
{
    int from = 0, to = 0;
    if (!selectionInSource(from, to)) return;
    QString s = m_source;
    int lineEnd = int(s.indexOf(QLatin1Char('\n'), to));
    if (lineEnd < 0) lineEnd = int(s.size());
    const QString rule = QStringLiteral("\n\n---\n");
    s.insert(lineEnd, rule);
    commitFormatting(s, lineEnd + int(rule.size()), lineEnd + int(rule.size()));
}

MarkdownEditor::FormatState MarkdownEditor::formatState() const
{
    // Cheap: only the caret's line (the raw block is the source line).
    FormatState state;
    if (!cursorInRawRegion()) return state;
    const QTextCursor cursor = textCursor();
    const QString line = cursor.block().text();
    const int column = cursor.positionInBlock();
    const auto m = blockPrefixPattern().match(line);
    const QString p = m.captured(2).trimmed();
    if (p.startsWith(QLatin1Char('#'))) { state.block = BlockStyle::Heading; state.headingLevel = int(p.size()); }
    else if (p.startsWith(QLatin1Char('>'))) state.block = BlockStyle::Quote;
    else if (p.contains(QLatin1Char('['))) state.block = BlockStyle::Task;
    else if (!p.isEmpty() && p.at(0).isDigit()) state.block = BlockStyle::Numbered;
    else if (!p.isEmpty()) state.block = BlockStyle::Bullet;
    state.bold = spanActiveAt(line, column, QStringLiteral("**"), false);
    state.italic = spanActiveAt(line, column, QStringLiteral("*"), true)
        || spanActiveAt(line, column, QStringLiteral("_"), false);
    state.strike = spanActiveAt(line, column, QStringLiteral("~~"), false);
    state.code = spanActiveAt(line, column, QStringLiteral("`"), false);
    return state;
}
