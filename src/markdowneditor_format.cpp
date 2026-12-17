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
    m_sourceDirty = true;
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
