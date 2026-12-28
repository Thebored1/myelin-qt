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

MarkdownEditor::MarkdownEditor(QWidget *parent)
    : QTextEdit(parent)
{
    setAcceptDrops(false);
    setTabChangesFocus(false);
    setCursorWidth(0); // draw our own caret in paintEvent()
    // Notes read in the shared interface face (Inter), not the desktop
    // default, which may be monospace; code is Inter too.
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

    loadThemeColors();
    connect(Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] {
        loadThemeColors();
        // The formats are in the document: render it again, caret in place.
        const QTextCursor before = textCursor();
        const int anchor = before.anchor(), position = before.position();
        const bool modified = document()->isModified();
        rebuild();
        QTextCursor cursor(document());
        const int last = document()->characterCount() - 1;
        const QSignalBlocker blocker(this);
        cursor.setPosition(qBound(0, anchor, last));
        cursor.setPosition(qBound(0, position, last), QTextCursor::KeepAnchor);
        setTextCursor(cursor);
        document()->setModified(modified);
        QMetaObject::invokeMethod(this, &MarkdownEditor::formatStateChanged, Qt::QueuedConnection);
    });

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

void MarkdownEditor::loadThemeColors()
{
    m_fragmentCache.clear(); // rendered with the colours
    m_codeBackground = Theme::Raised;
    m_codeFormat = QTextCharFormat();
    m_codeFormat.setFontFamilies({Theme::CodeFamily});
    // Code sits a little smaller than the note text.
    m_codeFormat.setFontPointSize(Theme::NotePointSize * 0.88);
    m_codeFormat.setForeground(Theme::Code);

    m_markupFormat = QTextCharFormat();
    m_markupFormat.setForeground(Theme::TextMuted);

    m_rawBackground = Theme::Violet;
    m_rawBackground.setAlpha(28);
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
    QColor fill = Theme::Mark; // amber; the current match is the selection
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
    m_redoStack.clear();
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
    m_sourceDirty = true;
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
