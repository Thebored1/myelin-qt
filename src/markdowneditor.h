#pragma once

#include <QColor>
#include <QHash>
#include <QTextDocumentFragment>
#include <QSet>
#include <QTextLayout>
#include <QTextCharFormat>
#include <QTextEdit>
#include <QVector>

class QMouseEvent;
class QTextTable;
class QWheelEvent;

// Typora-style Markdown editor: everything is rendered inline except the
// source line(s) under the cursor, which stay raw and editable.
// m_source is the ONLY source of truth. Edits inside the raw region are
// applied as positional diffs; edits outside it are discarded, so rendered
// text can never overwrite the Markdown source.
class MarkdownEditor : public QTextEdit
{
    Q_OBJECT

public:
    explicit MarkdownEditor(QWidget *parent = nullptr);

    void setMarkdownSource(const QString &markdown);
    QString markdownSource() const;
    // The hint is drawn in paintEvent at the caret's own position: Qt's
    // built-in placeholder sits at the frame's left edge, outside the
    // centred reading column, so it is kept empty and mirrored here.
    void setPlaceholderText(const QString &text);
    QString currentLineSource() const;
    // Sentence around the caret, cleaned of Markdown markers. Used to seed
    // the Ctrl+K paragraph finder.
    QString sentenceAtCursor() const;
    // Inserts Markdown at the caret without moving it elsewhere: the line is
    // made raw, the source updated, and the caret placed after the insertion.
    void insertMarkdownAtCursor(const QString &markdown);

    // ---- Formatting (toolbar / shortcuts). Every operation edits the
    // Markdown source, exactly as if the symbols had been typed, so the
    // toolbar and hand-written Markdown always agree.
    enum class Inline { Bold, Italic, Strike, Code };
    enum class BlockStyle { Paragraph, Heading, Bullet, Numbered, Task, Quote };
    struct FormatState
    {
        bool bold = false, italic = false, strike = false, code = false;
        BlockStyle block = BlockStyle::Paragraph;
        int headingLevel = 0; // 1-6 when block == Heading
    };
    void toggleInline(Inline style);
    void setBlockStyle(BlockStyle style, int headingLevel = 0); // toggles back to paragraph

    // Ctrl+F. direction 0 = from the current match (typing refines it),
    // 1 = next, -1 = previous; wraps. Selects the match (the caret moves
    // there) and highlights every match. Returns {index, total}; index -1
    // when nothing matches. Hidden markup never matches.
    QPair<int, int> findStep(const QString &query, int direction);
    void clearFind();
    // History covers source edits and formatting (not cursor movement).
    bool canUndo() const { return !m_undoStack.isEmpty(); }
    bool canRedo() const { return !m_redoStack.isEmpty(); }
    void undo();
    void redo();
    void insertLink(const QString &url);
    void insertCodeBlock();
    void insertTable(int rows = 2, int columns = 3);
    void insertHorizontalRule();
    FormatState formatState() const;

    // Test hook: the prose measure in pixels (Theme::ReadingColumnPx). The
    // actual wrap width is this, or the pane width when narrower.
    qreal readingColumnWidth() const { return m_columnWidth; }

signals:
    void sourceChanged();
    // Precise source edit (typing in the raw line or a table cell), so
    // listeners such as anchor reference tracking never rescan the whole
    // note on a keystroke. A negative start means "unknown/full change".
    void sourceEdited(int sourcePosition, int removedLength, int addedLength);
    void formatStateChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void changeEvent(QEvent *event) override;
    void loadThemeColors();
    // Pastes become Markdown: HTML (tables, lists, headings, links) is
    // converted, plain text inserted as is. Rich formatting never reaches
    // the document, so it can't leak into the Markdown source.
    void insertFromMimeData(const QMimeData *source) override;

public:
    static QString htmlToMarkdown(const QString &html);
    // Qt's internal frame/table markers (U+FDD0, U+FDD1) and object
    // placeholders must never end up in Markdown.
    static bool stripInternalChars(QString &text);

private:
    struct Construct
    {
        enum Kind { Single, Fence, Table, Code };
        int first = 0;
        int last = 0;
        Kind kind = Single;
        bool operator==(const Construct &o) const
        {
            return first == o.first && last == o.last && kind == o.kind;
        }
    };
    struct RenderedRange
    {
        int base = -1;               // first rendered block
        QVector<int> blockToLine;    // from base
        QVector<int> constructStart; // first block of each construct
    };

    // A table or code block that may be wider than the pane and scrolls
    // horizontally without moving the rest of the note.
    struct ScrollBlock
    {
        QTextTable *table = nullptr;
        int firstLine = -1;
        int lastLine = -1;
        qreal width = 0;
        bool code = false;
        QVector<qreal> natural; // tables: capped natural column widths
        qreal content = 0;      // code: widest line plus padding
    };
    // The prose column actually shown: the reading measure, or less in a
    // narrow pane. Blocks are at least this wide and scroll only past it.
    qreal visibleColumn() const;
    // Scroll the code/table block holding the caret so the caret is shown.
    void followCaretInBlock();

    // Per-source-line rendering facts, computed once per rebuild so that
    // painting never parses Markdown (paintEvent runs on every scroll).
    struct LineDecor
    {
        enum Kind : quint8 { Plain, List, Quote, IndentedCode, Heading };
        Kind kind = Plain;
        quint8 level = 0;      // list nesting level, or heading level 1-6
        quint8 quoteDepth = 0; // number of leading '>'
        qint8 task = -1;       // -1 not a task, 0 open, 1 done
        int number = -1;       // ordered list display number, -1 = bullet
        int stripChars = 0;    // source prefix not rendered (markers)
    };
    static QVector<LineDecor> computeDecor(const QStringList &lines);
    static int leftMarginFor(const LineDecor &decor);
    static void applySpacing(QTextBlockFormat &format, const LineDecor &decor, bool afterTable);

    struct UndoSnapshot
    {
        QString source;
        int line = 0;
        int column = 0;
    };

    struct CellMap
    {
        int docStart = 0;
        int docEnd = 0;
        int sourceStart = 0;
        int sourceEnd = 0;
    };

    void rebuild();
    RenderedRange renderConstructs(QTextCursor &cursor, const QVector<Construct> &constructs,
                                   int from, int to, bool first, bool &afterTable,
                                   bool &tableGapPending, int tail);
    void applyLineHeights(int firstBlock, int lastBlock);
    void updateRegionBlocks();
    bool rerenderRegion();
    QVector<Construct> layoutConstructs(const QStringList &lines,
                                        const QVector<LineDecor> &decor) const;
    QVector<Construct> layoutConstructs(const QVector<Construct> &parsed,
                                        const QVector<LineDecor> &decor) const;
    void measureColumn();
    void applyColumnLayout();
    QPointF documentOffset() const;
    QTextTable *insertCodeTable(QTextCursor &cursor, int firstLine, int lastLine, bool fence,
                                int *holderBlock, QVector<int> *lineBlocks);
    void makeTableScrollable(QTextTable *table, int firstLine, int lastLine, bool code,
                             qreal width);
    void applyScrollFormats();
    void fitTableColumns(ScrollBlock &block) const;
    qreal scrollMaximum(const ScrollBlock &block) const;
    qreal blockX(const ScrollBlock &block) const;
    qreal visibleWidth(const ScrollBlock &block) const;
    qreal scrollLeft(const ScrollBlock &block, qreal value) const;
    QRectF scrollBarRect(const ScrollBlock &block) const;
    int scrollBarAt(const QPoint &viewportPos) const;
    int scrollIndexAtPoint(const QPoint &viewportPos) const;
    int scrollBlockAt(const QPoint &viewportPos) const;
    QPointF scrolledPoint(const QPointF &viewportPos) const;
    void scrollBlockBy(int index, qreal delta);
    void paintScrollBars(QPainter &painter);
    // Formatting helpers: selection <-> source offsets, and committing an
    // edited source with a new selection.
    bool selectionInSource(int &from, int &to);
    int sourceOffset(int documentPos) const;
    void commitFormatting(const QString &source, int selectFrom, int selectTo);
    static void lineColumn(const QString &source, int offset, int &line, int &column);
    QVector<Construct> parseConstructs(const QStringList &lines) const;
    void formatRawLine(QTextCursor &cursor, const QString &line);
    void applyDocumentChange(int position, int charsRemoved, int charsAdded);
    void rebuildCellMap();
    bool isTableSourceLine(int line) const;
    bool cursorInRenderedTableCell() const;
    void pushUndoSnapshot();
    bool ensureSelectionRaw(QTextCursor &cursor);
    int documentPosition(int line, int column) const;
    void onCursorMoved();
    void switchRegion(int firstLine, int lastLine, int cursorLine, int column);
    void openRegionForLine(int line, int column);
    bool cursorInRawRegion() const;
    void mergeWithPreviousLine();
    void mergeWithNextLine();
    bool isEditKey(QKeyEvent *event) const;
    int lineForBlock(int blockNumber) const;
    int firstBlockForLine(int line) const;
    void placeCursor(int line, int column);

    QString m_source;
    QString m_placeholder;
    QString m_sourceAtRegionStart;
    int m_rawFirstLine = -1;
    int m_rawLastLine = -1;
    int m_regionFirstBlock = -1;
    int m_regionLastBlock = -1;
    int m_rawDocStart = 0;
    int m_rawDocEnd = -1;
    bool m_rebuilding = false;

    QVector<int> m_blockToLine;
    // What the document shows: the constructs of the last render, the first
    // block of each, and the raw region they were rendered with.
    QVector<Construct> m_constructs;
    QVector<Construct> m_parseConstructs;
    QVector<int> m_constructStart;
    bool m_sourceDirty = false;
    int m_renderedRawFirst = -1;
    int m_renderedRawLast = -1;
    QVector<LineDecor> m_decor;
    QStringList m_lines; // m_source split, refreshed per rebuild (shared, no copy)
    QVector<CellMap> m_cells;
    QVector<ScrollBlock> m_scrollBlocks;
    QSet<QTextTable *> m_codeTables; // one-cell tables used for code blocks
    QHash<int, qreal> m_hscroll;     // scroll block first line -> pixels
    qreal m_columnWidth = 0;         // Theme::ReadingColumnPx
    qreal m_columnInset = 0;         // centring margin each side
    int m_scrollDrag = -1;           // scroll block being dragged
    qreal m_scrollDragStartX = 0;
    qreal m_scrollDragStartValue = 0;
    QVector<UndoSnapshot> m_undoStack;
    QVector<UndoSnapshot> m_redoStack;
    // Parsed HTML per construct: parsing is most of a re-render, and cursor
    // moves re-render the same constructs. Valid for one default font.
    QHash<QString, QTextDocumentFragment> m_fragmentCache;
    QFont m_fragmentFont;
    QHash<int, QTextBlockFormat> m_renderedBlockFormats;

    QTextCharFormat m_codeFormat;
    QTextCharFormat m_markupFormat;
    QTextCharFormat m_hiddenFormat;
    QColor m_codeBackground;
    QColor m_rawBackground;
};