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
        m_sourceDirty = true;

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
    m_sourceDirty = true;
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

    if (!m_sourceDirty) {
        if (line < 0 || line >= m_lines.size()) return;
        for (const Construct &construct : m_parseConstructs) {
            if (line < construct.first || line > construct.last) continue;
            int column = 0;
            if (construct.first == construct.last) {
                const int blockLength = qMax(1, cursor.block().length() - 1);
                column = qBound(0,
                                static_cast<int>(qreal(cursor.positionInBlock())
                                                 * m_lines.at(line).length() / blockLength),
                                static_cast<int>(m_lines.at(line).length()));
            }
            switchRegion(construct.first, construct.last, line, column);
            return;
        }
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
    m_sourceDirty = true;
    m_rawFirstLine = -1;
    m_rawLastLine = -1;
    openRegionForLine(joinLine, previousLength);
    emit sourceEdited(-1, 0, 0);
    emit sourceChanged();
}

void MarkdownEditor::mergeWithNextLine()
{
    QStringList lines = m_source.split(QLatin1Char('\n'));
    if (m_rawLastLine + 1 >= lines.size()) {
        return;
    }
    pushUndoSnapshot();
    const int joinColumn = static_cast<int>(lines.at(m_rawLastLine).length());
    const int line = m_rawLastLine;
    lines[line] += lines.at(line + 1);
    lines.removeAt(line + 1);
    m_source = lines.join(QLatin1Char('\n'));
    m_sourceDirty = true;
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

void MarkdownEditor::undo()
{
    if (m_rebuilding || m_undoStack.isEmpty()) return;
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

void MarkdownEditor::redo()
{
    if (m_rebuilding || m_redoStack.isEmpty()) return;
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

void MarkdownEditor::keyPressEvent(QKeyEvent *event)
{
    if (m_rebuilding) {
        QTextEdit::keyPressEvent(event);
        return;
    }

    const bool ctrl = event->modifiers() == Qt::ControlModifier;
    const bool ctrlShift = event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier);
    if (event->matches(QKeySequence::Undo) || (ctrl && event->key() == Qt::Key_Z)) {
        undo();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo) || (ctrlShift && event->key() == Qt::Key_Z)
        || (ctrl && event->key() == Qt::Key_Y)) {
        redo();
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
        const QTextCursor before = textCursor();
        const bool hadSelection = before.hasSelection();
        const int oldLine = lineForBlock(before.block().blockNumber());
        textCursor().insertBlock();

        // A freshly inserted block is not in the old block-to-source-line map
        // yet. Re-render the source now: the line that was left becomes
        // rendered, and only the caret's new line stays raw. Without this the
        // new block inherits the raw background and no later click can map it
        // back to its source line, leaving the whole edited note unrendered.
        int newLine = -1;
        if (!hadSelection && oldLine >= 0) {
            newLine = oldLine + 1;
        } else if (m_rawFirstLine >= 0) {
            const QStringList lines = m_source.split(QLatin1Char('\n'));
            int sourceStart = 0;
            for (int i = 0; i < m_rawFirstLine && i < lines.size(); ++i) {
                sourceStart += static_cast<int>(lines.at(i).length()) + 1;
            }
            const QTextCursor after = textCursor();
            const int sourcePosition = qBound(0,
                sourceStart + (after.position() - m_rawDocStart),
                static_cast<int>(m_source.size()));
            newLine = int(m_source.left(sourcePosition).count(QLatin1Char('\n')));
        }
        if (newLine >= 0) {
            const QStringList lines = m_source.split(QLatin1Char('\n'));
            newLine = qBound(0, newLine, int(lines.size()) - 1);
            m_rawFirstLine = newLine;
            m_rawLastLine = newLine;
            m_sourceDirty = true;
            rebuild();
            placeCursor(newLine, 0);
            ensureCursorVisible();
        }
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
                    painter.setPen(QPen(Theme::OnBrand, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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
