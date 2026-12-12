#pragma once

#include "sourceblock.h"

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QPointer>
#include <QVector>

#include <memory>

class QPdfDocument;
class QPdfPageRenderer;
class QTextLayout;
class QTimer;

// Reflowed reading column over a source's content-addressed blocks.
//
// Everything the PDF view does works here too, through the same block IDs
// and page-local offsets: drag/double/triple-click selection (across blocks),
// copy, Pin quote, the permanent marks of every pinned quote, the anchor
// highlight with its status colour, and the transient search-hit highlight
// that clears on a click elsewhere. Figures and tables are shown as crops of
// the original page, rendered off the GUI thread.
//
// Performance: layout is virtualised. Only blocks near the viewport are laid
// out exactly; the rest use an estimate refined in small idle slices, with
// the reading position held steady. Paint and mouse handling reuse cached
// QTextLayouts; hit-testing is a binary search over block tops.
class LiquidView : public QAbstractScrollArea
{
    Q_OBJECT
public:
    explicit LiquidView(QWidget *parent = nullptr);
    ~LiquidView() override;

    struct Mark
    {
        QByteArray blockId;
        int start = 0;
        int end = 0;
        QColor color;
    };

    struct SelectionSpan
    {
        QByteArray blockId;
        int blockStart = 0;
        int blockEnd = 0;
        int page = 0;
        int pageStart = 0;
        int pageEnd = 0;
        QString text;
    };

    void setBlocks(const QVector<SourceBlock> &blocks);
    const QVector<SourceBlock> &blocks() const { return m_blocks; }
    // Page renderer source for figure crops (PDF sources only).
    void setPdfDocument(QPdfDocument *document);
    void setPlaceholder(const QString &text);

    // Anchor under the editor cursor (stays until replaced or cleared).
    void setAnchorHighlight(const QByteArray &blockId, int start, int end, const QColor &color);
    // Search-hit preview: cleared by the next click outside it.
    void setTransientHighlight(const QByteArray &blockId, int start, int end, const QColor &color);
    // A span that crosses blocks (an old page-offset anchor, or a paragraph
    // that spans two reflowed blocks) is drawn in every block it covers, like
    // the PDF view's one-selection overlay.
    void setHighlights(const QVector<Mark> &marks, bool transient = false);
    void clearAnchorHighlight();
    bool hasTransientHighlight() const { return m_highlightTransient && !m_highlights.isEmpty(); }
    // Permanent marks for every pinned quote on this source.
    void setMarks(const QVector<Mark> &marks);
    // Scroll so the span is in view (about a third from the top).
    void scrollToSpan(const QByteArray &blockId, int start);

    // Reading position in source coordinates, for keeping the place when
    // switching between the liquid and original views.
    struct Position
    {
        int page = -1;
        qreal y = 0;   // page points
    };
    Position topPosition() const;
    void scrollToPosition(const Position &position);

    // Reading zoom (Ctrl+wheel, Ctrl+= / Ctrl+- / Ctrl+0), remembered.
    void setZoom(qreal zoom);
    qreal zoom() const { return m_zoom; }

    bool hasSelection() const;
    QString selectedText() const;
    QVector<SelectionSpan> selectionSpans() const;
    void clearSelection();
    // Select a known span (search hit) so Copy / Pin quote work without a drag.
    void selectSpan(const QByteArray &blockId, int start, int end);
    // Select every span in order; used when a search hit or legacy anchor
    // covers more than one block. Selection remains one continuous range,
    // exactly as a drag across those blocks would produce it.
    void selectSpans(const QVector<Mark> &spans);

    // Test/benchmark hooks.
    int exactCount() const;
    int highlightCount() const { return int(m_highlights.size()); }
    int markCount() const { return int(m_markList.size()); }
    // Test hook: the prose measure in pixels
    // (Theme::ReadingColumnPx at the current zoom), before the pane clamp.
    qreal readingColumnWidth() const { return m_columnMeasure; }
    qreal contentHeight() const { return m_tops.isEmpty() ? 0 : m_tops.last(); }

signals:
    void selectionChanged();
    void pinRequested();
    void transientCleared();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    bool isVisual(int index) const;
    qreal columnWidth() const;
    qreal columnLeft() const;
    qreal measureColumn() const;
    QFont fontFor(const QString &kind) const;
    qreal marginTop(int index) const;
    qreal estimateHeight(int index) const;
    qreal visualHeight(int index) const;
    qreal visualWidth(int index) const;
    QRectF visualArea(int index, qreal top) const;
    QTextLayout *layout(int index) const;
    void measure(int index);
    void rebuildTops();
    void relayout();
    void makeVisibleExact();
    void refineSome();
    int indexAtY(qreal y) const;      // content y -> block index (clamped)
    qreal textTop(int index) const { return m_tops.at(index) + marginTop(index); }
    bool positionAt(const QPointF &viewPoint, int *blockIndex, int *offset) const;
    bool orderedSelection(int *firstBlock, int *firstOffset, int *lastBlock, int *lastOffset) const;
    void drawSpan(QPainter *painter, int index, QTextLayout *layout, qreal x, qreal y,
                  int start, int end, const QColor &color) const;
    const QString &display(int index) const;
    int toDisplay(int index, int offset) const;
    int toSource(int index, int offset) const;
    void requestCrop(int index);
    void selectAll();
    void setSelection(int anchorBlock, int anchorOffset, int focusBlock, int focusOffset);

    QVector<SourceBlock> m_blocks;
    mutable QHash<int, QVector<int>> m_toDisplay; // only blocks with inserted spaces
    mutable QHash<int, QVector<int>> m_toSource;
    mutable QVector<QString> m_display;    // one-for-one display text, made lazily
    QHash<QByteArray, int> m_indexById;
    QVector<qreal> m_heights;              // content height per block at m_width
    QVector<char> m_exact;
    QVector<qreal> m_tops;                 // block i occupies [m_tops[i], m_tops[i+1])
    qreal m_width = -1;
    qreal m_zoom = 1.0;
    qreal m_columnMeasure = 720;   // Theme::ReadingColumnPx at m_zoom
    mutable QHash<int, QTextLayout *> m_layouts;
    mutable QHash<QString, QPair<qreal, qreal>> m_metrics; // kind -> avg char width, line spacing
    QTimer *m_refineTimer = nullptr;
    int m_refineCursor = 0;
    bool m_adjusting = false;

    QPointer<QPdfDocument> m_pdf;
    QPdfPageRenderer *m_renderer = nullptr;
    QHash<int, QImage> m_crops;            // block index -> crop at m_width
    QHash<quint64, int> m_pendingCrops;    // request -> block index
    QHash<int, quint64> m_cropRequested;

    QString m_placeholder;
    QHash<int, QVector<Mark>> m_marks;     // block index -> marks
    QVector<Mark> m_markList;
    QVector<Mark> m_highlights;            // active anchor / search highlight
    bool m_highlightTransient = false;

    int m_selAnchorBlock = -1;
    int m_selAnchorOffset = 0;
    int m_selFocusBlock = -1;
    int m_selFocusOffset = 0;
    bool m_selecting = false;
    qint64 m_lastDoubleClick = 0;
    // Dragging after a double-click extends the selection a word at a time.
    bool m_wordMode = false;
    int m_wordBlock = -1;
    int m_wordStart = 0;
    int m_wordEnd = 0;
};
