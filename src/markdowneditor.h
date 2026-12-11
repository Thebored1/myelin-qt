#pragma once

#include <QColor>
#include <QHash>
#include <QTextLayout>
#include <QTextCharFormat>
#include <QTextEdit>
#include <QVector>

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
    void insertLink(const QString &url);
    void insertCodeBlock();
    void insertTable(int rows = 2, int columns = 3);
    void insertHorizontalRule();
    FormatState formatState() const;

signals:
    void sourceChanged();
    void formatStateChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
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
        enum Kind { Single, Fence, Table };
        int first = 0;
        int last = 0;
        Kind kind = Single;
    };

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
    QString m_sourceAtRegionStart;
    int m_rawFirstLine = -1;
    int m_rawLastLine = -1;
    int m_regionFirstBlock = -1;
    int m_regionLastBlock = -1;
    int m_rawDocStart = 0;
    int m_rawDocEnd = -1;
    bool m_rebuilding = false;

    QVector<int> m_blockToLine;
    QVector<LineDecor> m_decor;
    QStringList m_lines; // m_source split, refreshed per rebuild (shared, no copy)
    QVector<CellMap> m_cells;
    QVector<UndoSnapshot> m_undoStack;
    QVector<UndoSnapshot> m_redoStack;
    mutable QHash<QString, QString> m_htmlCache;
    QHash<int, QTextBlockFormat> m_renderedBlockFormats;

    QTextCharFormat m_codeFormat;
    QTextCharFormat m_markupFormat;
    QTextCharFormat m_hiddenFormat;
    QColor m_codeBackground;
    QColor m_rawBackground;
};