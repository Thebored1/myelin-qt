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

namespace {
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
    return layoutConstructs(parseConstructs(lines), decor);
}

QVector<MarkdownEditor::Construct> MarkdownEditor::layoutConstructs(
    const QVector<Construct> &parsed, const QVector<LineDecor> &decor) const
{
    // Consecutive indented-code lines are one code block for layout: one
    // scrollable band, one natural width. Other callers keep per-line
    // constructs so raw editing stays line-granular.
    QVector<Construct> constructs;
    for (const Construct &construct : parsed) {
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
    QStringList lines;
    QVector<LineDecor> decor;
    QVector<Construct> constructs;
    QVector<Construct> parsed;
    if (m_sourceDirty) {
        lines = m_source.split(QLatin1Char('\n'));
        if (lines.size() != m_lines.size()) return false;
        decor = computeDecor(lines);
        auto sameDecor = [](const LineDecor &a, const LineDecor &b) {
            return a.kind == b.kind && a.level == b.level && a.quoteDepth == b.quoteDepth
                && a.task == b.task && a.number == b.number && a.stripChars == b.stripChars;
        };
        for (int i = 0; i < lines.size(); ++i) {
            if (oldFirst >= 0 && i >= oldFirst && i <= oldLast) continue; // edited in place, re-rendered
            if (lines.at(i) != m_lines.at(i) || !sameDecor(decor.at(i), m_decor.at(i))) return false;
        }
        parsed = parseConstructs(lines);
        if (parsed != m_parseConstructs) return false;
        constructs = layoutConstructs(parsed, decor);
        if (constructs != m_constructs) return false;
    } else {
        lines = m_lines;
        decor = m_decor;
        parsed = m_parseConstructs;
        constructs = m_constructs;
    }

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
    m_parseConstructs = parsed;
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
    m_sourceDirty = false;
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
    m_parseConstructs = parseConstructs(lines);
    const QVector<Construct> constructs = layoutConstructs(m_parseConstructs, m_decor);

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
    m_sourceDirty = false;
    m_rebuilding = false;
}

bool MarkdownEditor::isTableSourceLine(int line) const
{
    if (!m_sourceDirty) {
        for (const Construct &construct : m_parseConstructs) {
            if (line >= construct.first && line <= construct.last) {
                return construct.kind == Construct::Table;
            }
        }
        return false;
    }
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
