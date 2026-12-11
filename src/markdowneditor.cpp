#include "markdowneditor.h"

#include "markdownrenderer.h"

#include <QAbstractTextDocumentLayout>
#include <QFontDatabase>

#include "theme.h"
#include <QKeyEvent>
#include <QMimeData>
#include <QPaintEvent>
#include <QPainter>
#include <QKeySequence>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextTable>

#include <QSet>

namespace {
constexpr int kUndoLimit = 200;
// Note text is 90% of the UI font; headings scale from it. One table for both
// rendered and raw (editing) headings, so a heading never changes size when
// the cursor enters it.
constexpr qreal kBodyScale = 0.9;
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

MarkdownEditor::MarkdownEditor(QWidget *parent)
    : QTextEdit(parent)
{
    setAcceptDrops(false);
    setTabChangesFocus(false);
    setCursorWidth(0); // draw our own caret in paintEvent()
    QFont noteFont = font();
    noteFont.setPointSizeF(qMax<qreal>(8.0, noteFont.pointSizeF() * kBodyScale));
    setFont(noteFont);
    // Notes wrap to the window; nothing should ever need sideways scrolling.
    setLineWrapMode(QTextEdit::WidgetWidth);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    document()->setDocumentMargin(24);

    m_hiddenFormat = QTextCharFormat();
    m_hiddenFormat.setForeground(QColor(Qt::transparent));
    m_hiddenFormat.setFontPointSize(1);

    m_codeBackground = palette().color(QPalette::AlternateBase);
    m_codeFormat.setFontFamilies({QFontDatabase::systemFont(QFontDatabase::FixedFont).family()});
    m_codeFormat.setForeground(Theme::Code);

    m_markupFormat = QTextCharFormat();
    QColor markupColor = palette().color(QPalette::Mid);
    if (markupColor.lightness() < 90) {
        markupColor = QColor(0x8a, 0x8a, 0x8a);
    }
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
    connect(this, &QTextEdit::cursorPositionChanged, this, &MarkdownEditor::formatStateChanged);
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

    rebuild();
    placeCursor(0, 0);
    verticalScrollBar()->setValue(0);
    document()->setModified(false);
}

QString MarkdownEditor::markdownSource() const
{
    return m_source;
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
        QTextCharFormat format;
        format.setFontWeight(QFont::Bold);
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
void MarkdownEditor::rebuild()
{
    m_rebuilding = true;

    const int scrollValue = verticalScrollBar()->value();
    const QStringList lines = m_source.split(QLatin1Char('\n'));
    const QVector<Construct> constructs = parseConstructs(lines);
    m_decor = computeDecor(lines);
    m_lines = lines;

    document()->clear();
    document()->setDefaultFont(font());
    document()->setDocumentMargin(24);
    m_blockToLine.clear();
    m_cells.clear();
    m_renderedBlockFormats.clear();

    QTextCursor cursor(document());
    cursor.movePosition(QTextCursor::Start);

    const QTextBlockFormat defaultBlockFormat;
    bool first = true;
    bool afterTable = false;
    bool tableGapPending = false;

    for (const Construct &construct : constructs) {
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
        const bool constructHasText = !lines.at(construct.first).trimmed().isEmpty();
        const bool gapHere = tableGapPending && constructHasText;

        // Code fences look the same rendered and raw: every line, markers
        // included, is one monospace, single-spaced band, so editing never
        // changes a line's height or the text's font. Raw only reveals the
        // fence markers' full text; nothing in a fence is parsed as Markdown.
        const auto insertFenceLines = [&] {
            for (int line = construct.first; line <= construct.last; ++line) {
                if (line != construct.first) {
                    cursor.insertBlock(defaultBlockFormat);
                }
                const QString &text = lines.at(line);
                const QString trimmed = text.trimmed();
                const bool marker = trimmed.startsWith(QStringLiteral("```"))
                    || trimmed.startsWith(QStringLiteral("~~~"));
                QTextBlockFormat format = cursor.blockFormat();
                format.setBackground(m_codeBackground);
                format.setLineHeight(100, QTextBlockFormat::ProportionalHeight);
                if (!marker) {
                    cursor.insertText(text, m_codeFormat);
                } else {
                    QTextCharFormat dim = m_codeFormat;
                    dim.setForeground(m_markupFormat.foreground());
                    // Rendered: the language label stands in for the fence.
                    cursor.insertText(raw ? text : trimmed.mid(3).trimmed(), dim);
                    if (cursor.block().text().isEmpty()) {
                        // An empty block takes its height from the block's
                        // char format: keep it the code font's height.
                        cursor.setBlockCharFormat(m_codeFormat);
                    }
                }
                cursor.setBlockFormat(format);
            }
        };

        if (construct.kind == Construct::Fence) {
            insertFenceLines();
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

            const auto cached = m_htmlCache.constFind(markdown);
            QString html;
            if (cached != m_htmlCache.constEnd()) {
                html = cached.value();
            } else {
                html = MarkdownRenderer::toQtHtml(markdown);
                if (m_htmlCache.size() >= kHtmlCacheLimit) {
                    m_htmlCache.clear();
                }
                m_htmlCache.insert(markdown, html);
            }
            cursor.insertHtml(html);

            for (int b = firstBlock; b < document()->blockCount(); ++b) {
                QTextCursor blockCursor(document()->findBlockByNumber(b));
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
        }
        mapped:

        const int lastBlock = document()->blockCount() - 1;
        m_blockToLine.resize(document()->blockCount());

        if (raw) {
            int block = firstBlock;
            for (int line = construct.first; line <= construct.last && block <= lastBlock; ++line, ++block) {
                m_blockToLine[block] = line;
            }
            for (; block <= lastBlock; ++block) {
                m_blockToLine[block] = construct.last;
            }
        } else if (construct.kind == Construct::Table) {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                const QTextBlock block = document()->findBlockByNumber(b);
                QTextCursor blockCursor(block);
                QTextTable *table = blockCursor.currentTable();
                if (!table) {
                    m_blockToLine[b] = construct.first;
                    continue;
                }
                const int row = table->cellAt(blockCursor).row();
                m_blockToLine[b] = qMin(construct.last, construct.first + (row == 0 ? 0 : row + 1));
            }
        } else if (construct.kind == Construct::Fence) {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                m_blockToLine[b] = qMin(construct.last, construct.first + (b - firstBlock));
            }
        } else {
            for (int b = firstBlock; b <= lastBlock; ++b) {
                m_blockToLine[b] = construct.first;
            }
        }

        if (!raw) {
            for (int b = firstBlock; b <= lastBlock && b < m_blockToLine.size(); ++b) {
                const int line = m_blockToLine.at(b);
                if (line < 0 || m_renderedBlockFormats.contains(line)) {
                    continue;
                }
                QTextCursor blockCursor(document()->findBlockByNumber(b));
                m_renderedBlockFormats.insert(line, blockCursor.blockFormat());
            }
        }

        afterTable = !raw && construct.kind == Construct::Table;
        // The "gap below table" waits across blank lines for the next line
        // that has content.
        if (afterTable) {
            tableGapPending = true;
        } else if (constructHasText) {
            tableGapPending = false;
        }
    }

    // One pass, part of the rebuild that already touches every block. Blocks
    // that set their own height (collapsed code-fence markers) keep it.
    for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
        QTextBlockFormat format = block.blockFormat();
        if (format.lineHeightType() == QTextBlockFormat::SingleHeight) {
            format.setLineHeight(kLineHeightPercent, QTextBlockFormat::ProportionalHeight);
            QTextCursor(block).setBlockFormat(format);
        }
    }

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
    return !cursorInRawRegion() && textCursor().currentTable() != nullptr;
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
        emit sourceChanged();
        return;
    }
    m_source.replace(sourceStart + (position - rawDocStart), charsRemoved, added);
    m_rawDocEnd += charsAdded - charsRemoved;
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
    rebuild();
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
    const QTextBlock first = document()->firstBlock();
    const QRectF firstRect = document()->documentLayout()->blockBoundingRect(first);
    const QRect firstCursor = cursorRect(QTextCursor(first));
    const QPointF offset(firstRect.x() - firstCursor.x(),
                         firstRect.y() - firstCursor.y());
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
            painter.drawText(QPointF(4, baseline), QString(decor.level, QLatin1Char('#')));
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
                const qreal x = document()->documentMargin() + 18 * d + 2;
                painter.drawRect(QRectF(x, y, 3, height));
            }
            continue;
        }

        if (decor.kind == LineDecor::List) {
            const qreal x = document()->documentMargin() + 40 + 24 * decor.level - 22;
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
                    painter.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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
