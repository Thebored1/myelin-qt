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

signals:
    void sourceChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    struct Construct
    {
        enum Kind { Single, Fence, Table };
        int first = 0;
        int last = 0;
        Kind kind = Single;
    };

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