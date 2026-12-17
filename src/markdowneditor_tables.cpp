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
