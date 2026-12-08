#include "markdowneditor.h"

#include "markdownrenderer.h"

#include <QAbstractTextDocumentLayout>
#include <QFontDatabase>

#include "theme.h"
#include <QKeyEvent>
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

MarkdownEditor::MarkdownEditor(QWidget *parent)
    : QTextEdit(parent)
{
    setAcceptDrops(false);
    setTabChangesFocus(false);
    setCursorWidth(0); // draw our own caret in paintEvent()
    document()->setDocumentMargin(24);
    QFont bodyFont(Theme::UiFamily, Theme::UiPointSize + 2);
    document()->setDefaultFont(bodyFont);

    m_hiddenFormat = QTextCharFormat();
    m_hiddenFormat.setForeground(QColor(Qt::transparent));
    m_hiddenFormat.setFontPointSize(1);

    m_codeBackground = palette().color(QPalette::AlternateBase);
    m_codeFormat.setFontFamilies({Theme::MonoFamily, QStringLiteral("DejaVu Sans Mono"),
                                  QFontDatabase::systemFont(QFontDatabase::FixedFont).family()});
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
}

void MarkdownEditor::setMarkdownSource(const QString &markdown)
{
    QString normalized = markdown;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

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

    const QRegularExpression listMarker(QStringLiteral("^(\\s*)([-*+]|\\d+\\.)([ \\t]+)"));
    const auto listMatch = listMarker.match(line);
    if (listMatch.hasMatch()) {
        mark(static_cast<int>(listMatch.capturedStart(2)),
             static_cast<int>(listMatch.capturedEnd(3)),
             m_hiddenFormat);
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
    styleDelimited(QRegularExpression(QStringLiteral("\\[([^\\]]*)\\]\\([^)]*\\)")),
                   1, linkFormat);

    if (headingLevel > 0) {
        static constexpr qreal kHeadingScale[] = {1.0, 2.0, 1.5, 1.25, 1.1, 1.05, 1.0};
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

    document()->clear();
    document()->setDefaultFont(font());
    document()->setDocumentMargin(24);
    QFont bodyFont(Theme::UiFamily, Theme::UiPointSize + 2);
    document()->setDefaultFont(bodyFont);
    m_blockToLine.clear();
    m_cells.clear();
    m_renderedBlockFormats.clear();

    QTextCursor cursor(document());
    cursor.movePosition(QTextCursor::Start);

    const QTextBlockFormat defaultBlockFormat;
    bool first = true;
    bool afterTable = false;

    for (const Construct &construct : constructs) {
        const bool raw = m_rawFirstLine >= 0
            && construct.first <= m_rawLastLine
            && construct.last >= m_rawFirstLine;

        if (first) {
            first = false;
        } else if (!afterTable) {
            cursor.insertBlock(defaultBlockFormat);
        }

        const int firstBlock = cursor.block().blockNumber();

        if (raw) {
            for (int line = construct.first; line <= construct.last; ++line) {
                if (line != construct.first) {
                    cursor.insertBlock(defaultBlockFormat);
                }
                formatRawLine(cursor, lines.at(line));
                QTextBlockFormat format = m_renderedBlockFormats.value(line);
                format.setBackground(m_rawBackground);
                if (isListItem(lines.at(line))) {
                    format.setLeftMargin(40);
                }
                cursor.setBlockFormat(format);
            }
        } else if (construct.kind == Construct::Fence) {
            for (int line = construct.first; line <= construct.last; ++line) {
                if (line != construct.first) {
                    cursor.insertBlock(defaultBlockFormat);
                }
                const QString trimmed = lines.at(line).trimmed();
                QTextBlockFormat format = cursor.blockFormat();
                if (trimmed.startsWith(QStringLiteral("```")) || trimmed.startsWith(QStringLiteral("~~~"))) {
                    format.setLineHeight(25, QTextBlockFormat::ProportionalHeight);
                } else {
                    format.setBackground(m_codeBackground);
                    cursor.insertText(lines.at(line), m_codeFormat);
                }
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
            } else if (construct.kind == Construct::Single
                       && isListItem(lines.at(construct.first))) {
                // Render only the item text. Qt's <ul><li> importer would
                // add an extra empty block, changing the gap when this
                // line becomes raw. The bullet is drawn in paintEvent().
                static const QRegularExpression marker(
                    QStringLiteral("^\\s*(?:[-*+]|\\d+\\.)\\s+"));
                markdown = lines.at(construct.first);
                markdown.remove(marker);
            }

            const auto cached = m_htmlCache.constFind(markdown);
            QString html;
            if (cached != m_htmlCache.constEnd()) {
                html = cached.value();
            } else {
                html = MarkdownRenderer::toHtml(markdown);
                if (m_htmlCache.size() >= kHtmlCacheLimit) {
                    m_htmlCache.clear();
                }
                m_htmlCache.insert(markdown, html);
            }
            cursor.insertHtml(html);

            if (construct.kind == Construct::Single
                && isListItem(lines.at(construct.first))) {
                for (int b = firstBlock; b < document()->blockCount(); ++b) {
                    QTextCursor blockCursor(document()->findBlockByNumber(b));
                    QTextBlockFormat format = blockCursor.blockFormat();
                    format.setTopMargin(0);
                    format.setBottomMargin(0);
                    format.setLeftMargin(40);
                    blockCursor.setBlockFormat(format);
                }
            }
        }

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
    const QStringList lines = m_source.split(QLatin1Char('\n'));

    const QRegularExpression heading(QStringLiteral("^(#{1,6})(\\s+)"));
    const QRegularExpression listMarker(QStringLiteral("^(\\s*)([-*+]|\\d+\\.)([ \\t]+)"));

    for (int b = 0; b < document()->blockCount(); ++b) {
        const QTextBlock block = document()->findBlockByNumber(b);
        if (!block.isValid() || block.text().trimmed().isEmpty()) {
            continue;
        }
        if (QTextCursor(block).currentTable() != nullptr) {
            continue;
        }
        const int line = lineForBlock(b);
        if (line < 0 || line >= lines.size()) {
            continue;
        }
        const QString text = lines.at(line);
        const bool raw = m_rawFirstLine >= 0
            && line >= m_rawFirstLine && line <= m_rawLastLine;

        const auto listMatch = listMarker.match(text);
        if (listMatch.hasMatch()) {
            const QRectF rect = document()->documentLayout()->blockBoundingRect(block);
            const int baseline = static_cast<int>(rect.top() - offset.y()) + metrics.ascent();
            if (raw) {
                painter.setPen(m_markupFormat.foreground().color());
                painter.drawText(QPointF(4, baseline), listMatch.captured(2));
            }
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(QPointF(40, baseline), QStringLiteral("•"));
            continue;
        }

        if (!raw) {
            continue;
        }
        const auto headingMatch = heading.match(text);
        if (headingMatch.hasMatch()) {
            const QRectF rect = document()->documentLayout()->blockBoundingRect(block);
            const int baseline = static_cast<int>(rect.top() - offset.y()) + metrics.ascent();
            painter.setPen(m_markupFormat.foreground().color());
            painter.drawText(QPointF(4, baseline),
                             QString(static_cast<qsizetype>(headingMatch.capturedLength(1)),
                                     QLatin1Char('#')));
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